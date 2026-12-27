#pragma once

#include <cstddef>
#include <cstdint>

class Memory;
class Z80;

/// A call open at some instruction: the CALL / RST instruction's address and the physical page it ran from
struct CodeCaller
{
    uint16_t pc = 0;
    uint32_t page = 0;  ///< Memory::ExecPhysOffset >> 14
    bool operator==(const CodeCaller& other) const { return pc == other.pc && page == other.page; }
};

/// The Z80's open calls, followed from its CALL / RST / RET while hooked (Z80::AddFlowHook): who called the code
/// that runs now. The emulation thread's only; Start / Stop with the CPU held (Emulator::CpuHold). A jump out of a
/// routine or an SP reload drops the frames it abandoned at the next call or return; an interrupt's return pops
/// nothing it did not push. Calls open before Start are not known
class ShadowCallStack
{
public:
    static constexpr size_t kMaxFrames = 64;  ///< deeper: the outermost dropped (the innermost are the ones asked)

    ShadowCallStack() = default;
    ShadowCallStack(const ShadowCallStack&) = delete;
    ShadowCallStack& operator=(const ShadowCallStack&) = delete;
    ~ShadowCallStack();

    /// Empty, then hooked to `cpu` (may be null: stays empty); `memory` (may be null) gives the callers' pages.
    /// False when the CPU has no free flow listener
    bool Start(Z80* cpu, Memory* memory);
    void Stop();
    bool IsHooked() const { return _cpu != nullptr; }

    /// A CALL / RST at `at` pushed its return address to `slot`; a return popped the one at `slot`
    void Call(uint16_t at, uint16_t slot);
    void Return(uint16_t slot);
    size_t Depth() const { return _depth; }

    /// The innermost open calls into `out`, innermost first, `max` at most; returns how many
    size_t Innermost(CodeCaller* out, size_t max) const;

private:
    struct Frame
    {
        uint16_t slot = 0;
        CodeCaller caller;
    };

    Z80* _cpu = nullptr;
    Memory* _memory = nullptr;
    Frame _stack[kMaxFrames]{};
    size_t _depth = 0;
};
