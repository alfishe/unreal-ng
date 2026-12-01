#pragma once

/// @file rzxintap.h
/// @brief The one IN hook RZX playback and recording share (design §4, §12):
/// Z80::in hands every IN result to EmulatorContext::rzxIn when it is set.
/// The player answers with the recorded value, the recorder stores the value
/// and returns it unchanged. One pointer for both keeps the IN path at a
/// single predictable null test when neither runs (RZ-N1).

#include <cstdint>

namespace rzx
{
    class IRzxInTap
    {
    public:
        /// Every IN the CPU executes, after the devices answered: the byte the CPU gets
        virtual uint8_t OnIn(uint16_t port, uint8_t deviceValue, uint16_t pc) = 0;

    protected:
        ~IRzxInTap() = default;
    };
}  // namespace rzx
