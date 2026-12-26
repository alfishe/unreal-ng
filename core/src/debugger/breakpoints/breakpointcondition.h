#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "emulator/cpu/z80.h"

class IDebugTarget;
class LabelManager;
class Memory;
struct EmulatorState;

/// The condition of a breakpoint or a tap (conditional-breakpoints design F1, breakpoint-taps
/// conditions-and-callbacks.md): an expression compiled once into a program, evaluated on the emulation thread only
/// after the breakpoint's trigger matched. The canonical language is Unreal's (debugger-model rules.md §5.3):
///
///   precedence (high to low): ! ~ - (unary), M(x) W(x) a->b x@prev | * / % | + - | << >> | comparisons | & | ^ | | |
///   && | ||
///
/// `x@prev` is the value x had at this condition's evaluation before (x itself the first time): `M(5C78) <
/// M(5C78)@prev` on a write tap holds when the byte went down. A branch && / || skips does not update its @prev.
///
/// Numbers are decimal (`123`, `123d`); `#FF`, `$FF`, `0xFF`, `0FFh` are hex; `'c'` is a character.
/// Names are case-insensitive. A false condition costs no store; an error is reported once and the breakpoint is
/// marked, never stopped on.

/// Which language a text is in. The printed (canonical) form is always Unreal
enum class BreakpointConditionDialect : uint8_t
{
    Unreal = 0,  ///< comparisons bind tighter than & ^ |
    C            ///< C precedence (& ^ | tighter than && ||, looser than comparisons)
};

/// The accesses a breakpoint can be triggered by (BRK_MEM_* and BRK_IO_* folded together): a condition may only
/// use the access operands its trigger can supply
enum BreakpointConditionTrigger : uint8_t
{
    BRK_COND_EXEC = 0x01,
    BRK_COND_READ = 0x02,
    BRK_COND_WRITE = 0x04,
    BRK_COND_PORT_IN = 0x08,
    BRK_COND_PORT_OUT = 0x10,
    BRK_COND_ANY = 0x1F,  ///< no checks (a tool evaluating an expression on its own)
    /// Not a trigger: the breakpoint is another CPU's (a debug target). The machine's FD, DOS and T are refused,
    /// the pages are the CPU's own
    BRK_COND_TARGET = 0x20
};

/// The access that triggered the evaluation. kNone where the access has no such part (Unreal: FFFFFFFF)
struct BreakpointConditionAccess
{
    static constexpr uint32_t kNone = 0xFFFF'FFFFu;
    uint32_t readAddress = kNone;   ///< RD / MRA
    uint32_t writeAddress = kNone;  ///< WR / MWA
    uint32_t memoryValue = kNone;   ///< MDT / MRV / MWV
    uint32_t portIn = kNone;        ///< IN / PRA
    uint32_t portOut = kNone;       ///< OUT / PWA
    uint32_t portValue = kNone;     ///< VAL (port) / PWV
};

/// The operands only a machine answers (platform-debugging P4): the Next's register file, its beam and its copper.
/// The main CPU's breakpoints get the machine's (EmulatorContext::pConditionMachine); without one the operand is an
/// error ("no NR here"), which the dry run of the compile reports
class IBreakpointConditionMachine
{
public:
    virtual ~IBreakpointConditionMachine() = default;
    /// NR(x): the register as a program's read through #253B returns it, without the read's side effects
    virtual bool NextRegister(uint8_t reg, uint8_t& value) const = 0;
    /// VC / HC: the beam's line counter (the copper's, NR #64 applied) and the pixel clock in the row
    virtual bool Beam(uint16_t& line, uint16_t& hc) const = 0;
    /// CPC: the copper's instruction index (0..1023)
    virtual bool CopperPc(uint16_t& pc) const = 0;
};

/// What an evaluation reads. The registers and the memory of the breakpoint's CPU; the state for the timing and the
/// ports. Any pointer may be null in a test: the operands that need it then evaluate to an error
struct BreakpointConditionContext
{
    const Z80Registers* cpu = nullptr;
    Memory* memory = nullptr;              ///< M(x) / W(x): DirectReadFromZ80Memory, no side effects; PM / PW: RAM pages
    const IDebugTarget* target = nullptr;  ///< another CPU's memory and pages (when `memory` is null): Peek, MapAddress
    const EmulatorState* state = nullptr;  ///< FRAME, FD, DOS, the paging latches, CPUSPEED
    const IBreakpointConditionMachine* machine = nullptr;  ///< NR(x), HC, VC, CPC
    BreakpointConditionAccess access;
    uint32_t hits = 0;                     ///< HITS: the condition-true hits before this one
};

enum class BreakpointConditionResult : uint8_t
{
    False = 0,
    True,
    Error
};

/// A compiled condition: immutable, shared by the descriptor that owns it and every copy of it - except the @prev
/// slots, which the evaluations write (on the emulation thread, the only one that evaluates)
class BreakpointConditionProgram
{
public:
    enum class Op : uint8_t
    {
        Const, Reg8, Reg16, Var, Mem8, Mem16, NextReg,
        PhysMem8, PhysMem16,  ///< PM(page, offset) / PW(page, offset): physical RAM (16K pages), page and offset popped
        Neg, Not, BitNot,
        Mul, Div, Mod, Add, Sub, Shl, Shr,
        Lt, Gt, Le, Ge, Eq, Ne,
        And, Xor, Or,
        JumpIfZero, JumpIfNotZero, Bool,
        Prev,  ///< x@prev: the slot `arg` holds x of the evaluation before; it takes x now
        End
    };
    struct Instruction
    {
        Op op = Op::End;
        uint8_t arg = 0;      ///< the register or the variable
        uint16_t target = 0;  ///< a jump's destination
        int64_t value = 0;    ///< a constant
    };

    /// A shape the evaluator answers without the stack machine (performance.md S4): `operand <cmp> constant`
    struct Fast
    {
        enum class Kind : uint8_t { None, Reg8, Reg16, Var, Mem8 } kind = Kind::None;
        Op compare = Op::Eq;  ///< Lt .. Ne
        uint8_t arg = 0;      ///< the register or the variable
        uint8_t mask = 0xFF;  ///< Reg8 only: (reg & mask)
        uint16_t address = 0; ///< Mem8 only
        int64_t constant = 0;
    };

    /// The text as written, and the canonical (Unreal, fully parenthesised) form
    const std::string& Source() const { return _source; }
    const std::string& Canonical() const { return _canonical; }
    /// Whether the condition names a label (it must be compiled again when the labels change)
    bool UsesLabels() const { return _usesLabels; }
    bool IsFast() const { return _fast.kind != Fast::Kind::None; }
    /// Whether the condition keeps values from its last evaluation (x@prev)
    bool UsesPrevious() const { return !_previous.empty(); }
    /// Forget the @prev values: the next evaluation starts again (x@prev is x then)
    void ResetPrevious() const { std::fill(_primed.begin(), _primed.end(), 0); }
    const std::vector<Instruction>& Code() const { return _code; }

    /// One evaluation. `error`, when the result is Error, says why ("address 1FFFF outside memory")
    BreakpointConditionResult Evaluate(const BreakpointConditionContext& context, std::string* error = nullptr) const noexcept;
    /// The stack machine alone (the reference the fast shapes are tested against)
    BreakpointConditionResult EvaluateCode(const BreakpointConditionContext& context, std::string* error = nullptr) const noexcept;

    /// Compiles `text`. Null with the reason (and the 1-based column) in `error`. `trigger` refuses access operands
    /// the breakpoint can never supply (RD on an execution breakpoint, VAL on a port-in breakpoint); `labels` may be
    /// null (a name then has to be an operand). The result is checked by a dry evaluation on `dryRun` when given
    static std::shared_ptr<const BreakpointConditionProgram> Compile(const std::string& text, uint8_t trigger,
                                                                     const LabelManager* labels, std::string& error,
                                                                     BreakpointConditionDialect dialect = BreakpointConditionDialect::Unreal,
                                                                     const BreakpointConditionContext* dryRun = nullptr);

    /// A condition dialect by name ("unreal", "c"); false for anything else
    static bool ParseDialect(const std::string& text, BreakpointConditionDialect& dialect);

private:
    friend class BreakpointConditionCompiler;
    std::string _source;
    std::string _canonical;
    std::vector<Instruction> _code;
    Fast _fast;
    bool _usesLabels = false;
    mutable std::vector<int64_t> _previous;  ///< per @prev: x at the evaluation before
    mutable std::vector<uint8_t> _primed;    ///< per @prev: evaluated once already
};

typedef std::shared_ptr<const BreakpointConditionProgram> BreakpointConditionPtr;
