#include "debugger/shadowcallstack.h"

#include <algorithm>

#include "emulator/cpu/z80.h"
#include "emulator/memory/memory.h"

namespace
{
void OnFlow(void* context, Z80*, Z80::FlowEvent event, uint16_t, uint16_t slot, uint16_t ret)
{
    auto* stack = static_cast<ShadowCallStack*>(context);
    switch (event)
    {
        case Z80::FlowEvent::Call:
            stack->Call(static_cast<uint16_t>(ret - 3), slot);  // CALL nn, CALL cc,nn: 3 bytes
            break;
        case Z80::FlowEvent::Rst:
            stack->Call(static_cast<uint16_t>(ret - 1), slot);
            break;
        case Z80::FlowEvent::Ret:
            stack->Return(slot);
            break;
    }
}
}  // namespace

ShadowCallStack::~ShadowCallStack()
{
    Stop();
}

bool ShadowCallStack::Start(Z80* cpu, Memory* memory)
{
    Stop();
    _depth = 0;
    _memory = memory;
    if (!cpu)
        return true;
    if (!cpu->AddFlowHook(&OnFlow, this))
        return false;
    _cpu = cpu;
    return true;
}

void ShadowCallStack::Stop()
{
    if (_cpu)
        _cpu->RemoveFlowHook(this);
    _cpu = nullptr;
}

void ShadowCallStack::Call(uint16_t at, uint16_t slot)
{
    // The stack grows down: frames at or below the new slot were abandoned (a jump out, an SP reload)
    while (_depth > 0 && _stack[_depth - 1].slot <= slot)
        _depth--;
    if (_depth == kMaxFrames)
    {
        std::move(_stack + 1, _stack + kMaxFrames, _stack);  // the outermost goes: the innermost are the ones asked
        _depth--;
    }
    Frame& frame = _stack[_depth++];
    frame.slot = slot;
    frame.caller.pc = at;
    frame.caller.page = _memory ? static_cast<uint32_t>(_memory->ExecPhysOffset(at) >> 14) : 0;
}

void ShadowCallStack::Return(uint16_t slot)
{
    // Frames below the popped slot were abandoned; the one at it returns (none: an interrupt's return, a RET to a
    // pushed address)
    while (_depth > 0 && _stack[_depth - 1].slot < slot)
        _depth--;
    if (_depth > 0 && _stack[_depth - 1].slot == slot)
        _depth--;
}

size_t ShadowCallStack::Innermost(CodeCaller* out, size_t max) const
{
    const size_t count = std::min(_depth, max);
    for (size_t i = 0; i < count; i++)
        out[i] = _stack[_depth - 1 - i].caller;
    return count;
}
