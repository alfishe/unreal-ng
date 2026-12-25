#include "portdecoder_pentagon512.h"

#include "common/modulelogger.h"

/// Pentagon 512k RAM page switching. Uses 32 pages [0..31] via port #7FFD bits [0..2] + bits [6..7]
void PortDecoder_Pentagon512::switchRAMPage(uint8_t value)
{
    Memory& memory = *_context->pMemory;

    // 5 bit RAM page index is created from bits [0..2][6..7]
    uint8_t bankRAM = value & 0b0000'0111;      // Bits [0:2]
    bankRAM |= ((value & 0b1100'0000) >> 3);    // Bits [6:7]

    memory.SetRAMPageToBank3(bankRAM);
}

/// A page mapped from outside (a debugger's slot 3): #7FFD says the same page, as switchRAMPage reads it back.
/// Screen (bit 3), ROM (bit 4) and the lock (bit 5) stay as they are
void PortDecoder_Pentagon512::SetRAMPage(uint8_t page)
{
    if (page > 31)
    {
        MLOGERROR("PortDecoder_Pentagon512::SetRAMPage - Invalid RAM page number %d, only pages 0-31 fit #7FFD", page);
    }

    uint8_t portValue = _state->p7FFD & 0b0011'1000;
    portValue |= page & 0b0000'0111;            // Page bits [0:2] -> bits [0:2]
    portValue |= (page & 0b0001'1000) << 3;     // Page bits [3:4] -> bits [6:7]
    _state->p7FFD = portValue;
}
