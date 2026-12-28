#include "stdafx.h"

#include "common/modulelogger.h"

#include "portdecoder_spectrum128.h"

#include "emulator/cpu/core.h"

#include "common/collectionhelper.h"
#include "common/stringhelper.h"
#include <map>
#include <vector>

/// region <Constructors / Destructors>

PortDecoder_Spectrum128::PortDecoder_Spectrum128(EmulatorContext* context) : PortDecoder(context)
{
    Spectrum128AyIoPort::Attach(_context, &_ayIoPort);
}

PortDecoder_Spectrum128::~PortDecoder_Spectrum128()
{
    Spectrum128AyIoPort::Attach(_context, nullptr);
    if (_context->pCore && _context->pCore->GetZ80() && _context->pCore->GetZ80()->readCycleLatch == this)
        _context->pCore->GetZ80()->SetReadCycleLatch(nullptr);
    MLOGDEBUG("PortDecoder_Spectrum128::~PortDecoder_Spectrum128()");
}

/// endregion </Constructors / Destructors>

/// region <Interface methods>

void PortDecoder_Spectrum128::reset()
{
    // ZX-Spectrum 128K ROM pages
    // 0 - SOS128 <-- Set after reset
    // 1 - SOS48

    // Explicitly reset port states to ensure consistent reset behavior
    EmulatorState& state = _context->emulatorState;
    state.p7FFD = 0x00;     // Reset port 0x7FFD to default (Screen 0, RAM bank 0, ROM 0, paging enabled)
    state.pBFFD = 0x00;     // Reset AY register select port
    state.pFFFD = 0x00;     // Reset AY data port
    state.pFE = 0xFF;       // Reset ULA port (border white, no sound)
    state.border_attr = 0x07;  // Sync border_attr with pFE bits 0-2 (white)

    // Set default 120K memory pages
    Memory& memory = *_context->pMemory;
    memory.SetROMPage(0);
    memory.SetRAMPageToBank1(5);
    memory.SetRAMPageToBank2(2);
    memory.SetRAMPageToBank3(0);

    // Set default border color to white
    _screen->SetBorderColor(COLOR_WHITE);

    // Reset memory paging lock latch

    // Explicitly force screen to SCREEN_NORMAL before port update
    // This is necessary because Port_7FFD_Out has an optimization that skips screen switching
    // if the screen number hasn't changed (0x00 -> 0x00), but during reset we need to ensure
    // the hardware screen state matches the port state regardless
    _screen->SetActiveScreen(SCREEN_NORMAL);

    // Set default memory paging state: RAM bank: 0; Screen: Normal (bank 5); ROM bank: 0; Disable paging: No
    Port_7FFD_Out(0x7FFD, 0x00, 0x0000);

    // Reads clock the paging latch (OnReadCycle): the Z80 calls it for the #7FFD decode only (IsPort_7FFD)
    if (_context->pCore && _context->pCore->GetZ80())
        _context->pCore->GetZ80()->SetReadCycleLatch(this, kPort7FFDMask, kPort7FFDMatch);
}

void PortDecoder_Spectrum128::OnReadCycle(uint16_t port, uint8_t value)
{
    // The Z80 matched the #7FFD decode. A fitted self-decoding card that claims the address (SounDrive mode 2:
    // #F1 / #F9) keeps the base decode out of its cycles, reads as writes (DecodePortOut)
    if (_selfDecodingClaims.IsClaimed(port))
        return;
    // The 74LS174 holds bits 0-5; Port_7FFD_Out ignores the write while the lock bit is set
    Port_7FFD_Out(port, static_cast<uint8_t>(value & 0x3F), _context->pCore->GetZ80()->m1_pc);
}

uint8_t PortDecoder_Spectrum128::DecodePortIn(uint16_t port, uint16_t pc)
{
    // The IDE board decodes first (UnrealSpeccy io.cpp order)
    if (uint8_t ideValue = 0xFF; TryIdePortIn(port, pc, ideValue))
        return ideValue;

    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_IN;
    /// endregion </Override submodule>

    uint8_t result = 0xFF;
    _lastPortDecoded = false;

    // AY #FFFD: A15=1, A14=1, A1=0. The AY-3-8910 does not decode the other
    // address bits, so mirrored ports (#FF05, #FF00, #C000...) select it on IN
    // too. Resolve mirrors to the canonical port BEFORE the weak FE (A0-only)
    // check - otherwise register readback via a mirror reaches the keyboard or
    // returns 0xFF and TurboSound players cannot detect the second chip
    // (same order as the OUT dispatch and the Pentagon decode table)
    // Port trace decode attribution (if-chain decoder: no mask/match table)
    PortDecodeDisposition disp;
    disp.decodeRuleIndex = PortTraceRule::kNoTable;

    // Full-decode low-byte claim override (see portdecoder.h): a registered
    // low-byte card owns this cycle, so the motherboard decode chain stands
    // down - the observer was already serviced by the Z80 I/O funnel tap and
    // its cached read value is the bus value. The raw-port placeholder keeps
    // an exact Beta-128 registered key unclaimed (R6)
    {
        uint16_t claimedPort = port; // identity placeholder: no arm below resolved yet
        if (OverrideDecodeForFullDecodeClaim(port, claimedPort, disp, /*isRead*/ true))
        {
            result = GetCachedFullDecodeInValue(port);
            _lastPortDecoded = true; // the card drives the bus: no floating bus
            OnPortInComplete(port, result, pc, disp);
            return result;
        }
    }

    if ((port & 0xC002) == 0xC000)
    {
        result = PeripheralPortIn(0xFFFD);
        disp.decodedPort = 0xFFFD;
    }
    // AY #BFFD: A15=1, A14=0, A1=0. A read is not decoded: the 128K's AY decode (service manual: BDIR and BC1
    // both low for a #BFFD read) keeps the chip off the bus, so the read floats. The +2A / +3 gate array differs
    // (its decoder reads the register there). docs/inprogress/2026-09-30-fusetest-core-defects claim 3
    else if ((port & 0xC002) == 0x8000)
    {
        disp.decodedPort = 0xBFFD;
    }
    else if (IsPort_FE(port))
    {
        // Call default implementation
        result = Default_Port_FE_In(port, pc);
        _lastPortDecoded = true;
        disp.decodedPort = 0x00FE;
        disp.wasHandledInline = true;
    }
    else if (uint8_t mouseReg = 0; Default_IsPort_KempstonMouse(port, mouseReg))
    {
        // Kempston Mouse (design §3.2: standard decode on machines without a documented deviation)
        result = Default_Port_KempstonMouse_In(port, pc);
        _lastPortDecoded = true;
        disp.decodedPort = port;
        disp.wasHandledInline = true;
    }
    else if (TryBeta128LowBytePortIn(port, result, disp))
    {
        // Beta 128 FDC ports: low byte decode, answer only while the TR-DOS ROM is paged in (outside it the port
        // stays undecoded and Z80::in() serves the floating bus)
    }
    else
    {
        result = PeripheralPortIn(port);
        // Identity decode: mark decoded only when a device actually responded
        if (_lastPortDecoded)
            disp.decodedPort = port;
    }
    disp.wasDecoded = _lastPortDecoded;

    /// region <Debug logging>

    // Check if port was not explicitly muted
    if (!key_exists(_loggingMutePorts, port))
    {
        // Determine RAM/ROM page where code executed from
        MLOGINFO("[In] [PC:%04X%s] Port: %02X; Value: %02X", pc, GetPCAddressLocator(pc).c_str(), port, result);
    }
    /// endregion </Debug logging>

    // Universal handler for breakpoints, tracking, analyzers
    OnPortInComplete(port, result, pc, disp);

    return result;
}

void PortDecoder_Spectrum128::DecodePortOut(uint16_t port, uint8_t value, uint16_t pc)
{
    // The IDE board decodes first (UnrealSpeccy io.cpp order)
    if (TryIdePortOut(port, value, pc))
        return;

    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    // Port trace decode attribution (if-chain decoder: no mask/match table)
    PortDecodeDisposition disp;
    disp.decodeRuleIndex = PortTraceRule::kNoTable;

    // Full-decode low-byte claim override (see portdecoder.h): a registered
    // low-byte card owns this cycle, so the motherboard decode chain stands
    // down - the observer was already serviced by the Z80 I/O funnel tap.
    // The raw-port placeholder keeps an exact Beta-128 registered key
    // unclaimed (R6)
    {
        uint16_t claimedPort = port; // identity placeholder: no arm below resolved yet
        if (OverrideDecodeForFullDecodeClaim(port, claimedPort, disp, /*isRead*/ false))
        {
            OnPortOutComplete(port, value, pc, disp);
            return;
        }
    }

    // A fitted self-decoding card (SounDrive mode 1 #0F/#1F/#4F/#5F, mode 2 #F1/#F3/#F9/#FB, Covox #FB) takes the
    // writes to its addresses: the card changes the base decode only while it is fitted (#F1 / #F9 are also in the
    // #7FFD and AY decodes). A Beta 128 keeps #1F / #5F while the TR-DOS ROM is paged in, as on the Pentagon.
    // Without a card the claim bitmap test is the only cost
    if (_selfDecodingClaims.IsClaimed(port) &&
        !((_context->emulatorState.flags & CF_TRDOS) && IsBeta128Port(port & 0x00FF)) &&
        DispatchSelfDecodingOut(port, value))
    {
        disp.decodedPort = port;
        disp.decodeRuleIndex = PortTraceRule::kNoMatch;
        disp.wasDecoded = true;
    }
    //    ZX Spectrum 128 / +2
    //    port: #7FFD
    else if (IsPort_7FFD(port))
    {
        Port_7FFD_Out(port, value, pc);
        // The ULA decodes A0 alone: an even address of the #7FFD decode (#7FFC) is its write too
        // (UnrealSpeccy io.cpp: the intro to Navy SEALs by rst7 writes #FC to both)
        if (IsPort_FE(port))
            Default_Port_FE_Out(port, value, pc);
        disp.decodedPort = 0x7FFD;
        disp.wasDecoded = true;
        disp.wasHandledInline = true;
    }
    else if (IsPort_BFFD(port))
    {
        Port_BFFD_Out(port, value, pc);
        disp.decodedPort = 0xBFFD;
        disp.wasDecoded = true;
        disp.wasHandledInline = true;
    }
    else if (IsPort_FFFD(port))
    {
        Port_FFFD_Out(port, value, pc);
        disp.decodedPort = 0xFFFD;
        disp.wasDecoded = true;
        disp.wasHandledInline = true;
    }
    else if (IsPort_FE(port))
    {
        Default_Port_FE_Out(port, value, pc);
        disp.decodedPort = 0x00FE;
        disp.wasDecoded = true;
        disp.wasHandledInline = true;
    }
    else if (TryBeta128LowBytePortOut(port, value, disp))
    {
        // Beta 128: the WD1793 and #FF take writes only while the TR-DOS ROM is paged in (they never did before)
    }
    else
    {
        if (_logger && _logger->GetLevel() <= LoggerLevel::LogWarning)
        {
            // Determine RAM/ROM page where code executed from
            MLOGWARNING("[Out] [PC:%04X%s] Port: %02X; Value: %02X", pc, GetPCAddressLocator(pc).c_str(), port, value);
        }
    }

    /// region <Debug logging>
    if (_logger && _logger->GetLevel() <= LoggerLevel::LogInfo)
    {
        // Check if port was not explicitly muted
        if (!key_exists(_loggingMutePorts, port))
        {
            // Determine RAM/ROM page where code executed from
            MLOGINFO("[Out] [PC:%04X%s] Port: %02X; Value: %02X", pc, GetPCAddressLocator(pc).c_str(), port, value);
        }
    }
    /// endregion </Debug logging>

    // Universal handler for breakpoints, tracking, analyzers
    OnPortOutComplete(port, value, pc, disp);
}

void PortDecoder_Spectrum128::SetRAMPage(uint8_t page)
{
    (void)page;
}

void PortDecoder_Spectrum128::SetROMPage(uint8_t page)
{
    (void)page;
}


/// endregion </Interface methods>

/// region <Helper methods>

bool PortDecoder_Spectrum128::IsPort_FE(uint16_t port)
{
    //    ZX Spectrum 128 / +2A
    //    Port: #FE
    //    Match pattern: xxxxxxxx xxxxxxx0
    //    Full pattern:  xxxxxxxx 11111110
    static const uint16_t port_FE_full      = 0b0000'0000'1111'1110;
    static const uint16_t port_FE_mask      = 0b0000'0000'0000'0001;
    static const uint16_t port_FE_match     = 0b0000'0000'0000'0000;

    // Compile-time check
    static_assert((port_FE_full & port_FE_mask) == port_FE_match && "Mask pattern incorrect");

    bool result = (port & port_FE_mask) == port_FE_match;

    return result;
}

bool PortDecoder_Spectrum128::IsPort_7FFD(uint16_t port)
{
    //    ZX Spectrum 128 / +2A
    //    Port: #7FFD
    //    Match pattern: 0xxxxxxx xxxxxx0x  (A15=0, A1=0)
    //    Full pattern:  01111111 11111101
    //    The additional memory features of the 128K/+2 are controlled by writes to port 0x7ffd.
    //    As normal on Sinclair hardware, the port address is in fact only partially decoded: the HAL10H8's BANK
    //    term is /A15 * /A1 * /IORQ * (/RD + /WR) (PAL readout, research.md claim 2). A fitted SounDrive in mode 2
    //    (#F1/#F9, also A15=0 A1=0) takes those cycles itself: see DecodePortOut and OnReadCycle
    static const uint16_t port_7FFD_full    = 0b0111'1111'1111'1101;
    static const uint16_t port_7FFD_mask    = kPort7FFDMask;   // A15, A1
    static const uint16_t port_7FFD_match   = kPort7FFDMatch;  // A15=0, A1=0

    // Compile-time check
    static_assert((port_7FFD_full & port_7FFD_mask) == port_7FFD_match && "Mask pattern incorrect");

    bool result = (port & port_7FFD_mask) == port_7FFD_match;

    return result;
}

bool PortDecoder_Spectrum128::IsPort_BFFD(uint16_t port)
{
    //    ZX Spectrum 128 / +2A
    //    Port: #BFFD
    //    Match pattern: 10xxxxxx xxxxxx0x
    //    Full pattern:  10111111 11111101
    //    AY music co-processor data register
    static const uint16_t port_BFFD_full    = 0b1011'1111'1111'1101;
    static const uint16_t port_BFFD_mask    = 0b1100'0000'0000'0010;
    static const uint16_t port_BFFD_match   = 0b1000'0000'0000'0000;

    // Compile-time check
    static_assert((port_BFFD_full & port_BFFD_mask) == port_BFFD_match && "Mask pattern incorrect");

    bool result = (port & port_BFFD_mask) == port_BFFD_match;

    return result;
}

bool PortDecoder_Spectrum128::IsPort_FFFD(uint16_t port)
{
    //    ZX Spectrum 128 / +2A
    //    Port: #BFFD
    //    Match pattern: 11xxxxxx xxxxxx0x
    //    Full pattern:  11111111 11111101
    //    AY music co-processor control register
    static const uint16_t port_FFFD_full    = 0b1111'1111'1111'1101;
    static const uint16_t port_FFFD_mask    = 0b1100'0000'0000'0010;
    static const uint16_t port_FFFD_match   = 0b1100'0000'0000'0000;

    // Compile-time check
    static_assert((port_FFFD_full & port_FFFD_mask) == port_FFFD_match && "Mask pattern incorrect");

    bool result = (port & port_FFFD_mask) == port_FFFD_match;

    return result;
}

/// endregion <Helper methods>

/// region <Port handlers>

void PortDecoder_Spectrum128::UpdateModelMemoryBanks()
{
    // p7FFD always holds the accepted value (a locked port ignores writes),
    // so it describes the mapping, locked or not
    _context->pMemory->SetRAMPageToBank3(_context->emulatorState.p7FFD & 0b00000111);
}

/// Port #7FFD (Memory) handler
/// \param value
void PortDecoder_Spectrum128::Port_7FFD_Out(uint16_t port, uint8_t value, uint16_t pc)
{
    /// region <Override submodule>
    uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    Memory &memory = *_context->pMemory;

    // Locked (bit 5 of the accepted value): the whole write is ignored until
    // reset, screen bit included, and the latch keeps the locking value
    if (IsPagingLocked())
        return;

    uint8_t bankRAM = value & 0b00000111;
    uint8_t screenNumber = (value & 0b00001000) >> 3;  // 0 = Normal (Bank 5), 1 = Shadow (Bank 7)
    uint8_t romPage = (value & 0b00010000) >> 4;

    memory.SetRAMPageToBank3(bankRAM);
    memory.SetROMPage(romPage);

    // Detect if screen switch requested. Do not switch screen if state not changed
    uint8_t prevScreenNumber = (_state->p7FFD & 0b00001000) >> 3;
    if (prevScreenNumber != screenNumber)
    {
        SpectrumScreenEnum screen = screenNumber ? SCREEN_SHADOW : SCREEN_NORMAL;
        _screen->SetActiveScreen(screen);
    }

    // Cache out port value in state
    _state->p7FFD = value;

    MLOGWARNING(DumpPortValue(0x7FFD, port, value, pc, Dump_7FFD_value(value).c_str()));
}

void PortDecoder_Spectrum128::Port_BFFD_Out(uint16_t port, uint8_t value, uint16_t pc)
{
    /// region <Override submodule>
    uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    // See: http://f.rdw.se/AY-3-8910-datasheet.pdf - Seems AY control register enumeration is wrong here
    // See: http://cpctech.cpc-live.com/docs/ay38912/psgspec.htm
    // See: https://softspectrum48.weebly.com/notes/ay-emulation-part-2-about-the-ay-3-8912

    // Cache out port value in state
    _state->pBFFD = value;

    // Route to registered peripheral handlers (TurboSound, etc.)
    PeripheralPortOut(0xBFFD, value);

    MLOGWARNING(DumpPortValue(0xBFFD, port, value, pc, Dump_BFFD_value(value).c_str()));
}

void PortDecoder_Spectrum128::Port_FFFD_Out(uint16_t port, uint8_t value, uint16_t pc)
{
    /// region <Override submodule>
    uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    // See: http://f.rdw.se/AY-3-8910-datasheet.pdf - Seems AY control register enumeration is wrong here
    // See: http://cpctech.cpc-live.com/docs/ay38912/psgspec.htm
    // See: https://softspectrum48.weebly.com/notes/ay-emulation-part-2-about-the-ay-3-8912

    // Cache out port value in state
    _state->pFFFD = value;

    // Route to registered peripheral handlers (TurboSound, etc.)
    PeripheralPortOut(0xFFFD, value);

    MLOGWARNING(DumpPortValue(0xFFFD, port, value, pc, Dump_FFFD_value(value).c_str()));
}

/// endregion </Port handlers>

/// region <Debug information>

std::string PortDecoder_Spectrum128::Dump_7FFD_value(uint8_t value)
{
    uint8_t bankRAM = value & 0b00000111;
    uint8_t screenNumber = (value & 0b00001000) >> 3;  // 0 = Normal (Bank 5), 1 = Shadow (Bank 7)
    uint8_t romPage = (value & 0b00010000) >> 4;
    bool isPagingDisabled = value & 0b00100000;

    std::string result = StringHelper::Format("RAM page 3 (C000-FFFF) bank: %d; Screen: %d; ROM: %d; #7FFD lock: %d", bankRAM, screenNumber, romPage, isPagingDisabled);

    return result;
}

std::string PortDecoder_Spectrum128::Dump_BFFD_value(uint8_t value)
{
    // See: http://cpctech.cpc-live.com/docs/ay38912/psgspec.htm
    // See: http://f.rdw.se/AY-3-8910-datasheet.pdf - Incorrect command register enumeration here
    static const char* AYCommandData[] =
    {
        "[Data] R0 - Channel A - fine tune (8-bit)",        // R0
        "[Data] R1 - Channel A - coarse tune (4-bit)",      // R1
        "[Data] R2 - Channel B - fine tune (8-bit)",        // R2
        "[Data] R3 - Channel B - coarse tune (4-bit)",      // R3
        "[Data] R4 - Channel C - fine tune (8-bit)",        // R4
        "[Data] R5 - Channel C - coarse tune (4-bit)",      // R5
        "[Data] R6 - Noise period (5-bit)",                 // R6
        "[Data] R7 - Mixer control Enable",                 // R7
        "[Data] R8 - Channel A - Amplitude (5-bit)",        // R8
        "[Data] R9 - Channel B - Amplitude (5-bit)",        // R9
        "[Data] R10 - Channel C - Amplitude (5-bit)",       // R10
        "[Data] R11 - Envelope period - fine (8-bit)",      // R11
        "[Data] R12 - Envelope period - coarse (8-bit)",    // R12
        "[Data] R13 - Envelope shape/cycle",                // R13
        "[Data] R14 - I/O Port A data store (8-bit)",       // R14
        "[Data] R15 - I/O Port B data store (8-bit)"        // R15
    };

    std::string result;

    uint8_t ayRegister = _state->pFFFD;     // Most recent access to port #FFFD contains selected AY register
    std::string dataString;
    std::string valueString;

    if (ayRegister <= 15)
    {
        dataString = AYCommandData[ayRegister];

        switch (ayRegister)
        {
            case 0: // Channel A - fine tune (8-bit)
                valueString = StringHelper::Format("0x%02X", value);
                break;
            case 1: // Channel A - coarse tune (4-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0000'1111);
                break;
            case 2: // Channel B - fine tune (8-bit)
                valueString = StringHelper::Format("0x%02X", value);
                break;
            case 3: // Channel B - coarse tune (4-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0000'1111);
                break;
            case 4: // Channel C - fine tune (8-bit)
                valueString = StringHelper::Format("0x%02X", value);
                break;
            case 5: // Channel C - coarse tune (4-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0000'1111);
                break;
            case 6: // Noise period (5-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0001'1111);
                break;
            case 7: // Enable control (Tone, Noise, IN/OUT)
            {
                uint8_t toneValue = value & 0b0000'0111;
                bool toneA = toneValue & 0b0000'0001;
                bool toneB = toneValue & 0b0000'0010;
                bool toneC = toneValue & 0b0000'0100;

                uint8_t noiseValue = (value & 0b0011'1000) >> 3;
                bool noiseA = noiseValue & 0b0000'0001;
                bool noiseB = noiseValue & 0b0000'0010;
                bool noiseC = noiseValue & 0b0000'0100;

                uint8_t inoutValue = (value & 0b1100'0000) >> 6;
                bool ioA = inoutValue & 0b0000'0001;
                bool ioB = inoutValue & 0b0000'0010;

                std::string toneString = StringHelper::Format("Tone A: %s; Tone B: %s, Tone C: %s", toneA ? "off" : "on", toneB ? "off" : "on", toneC ? "off" : "on");
                std::string noiseString = StringHelper::Format("Noise A: %s; Noise B: %s, Noise C: %s", noiseA ? "off" : "on", noiseB ? "off" : "on", noiseC ? "off" : "on");
                std::string inoutString = StringHelper::Format("IO A: %s, IO B: %s", ioA ? "out" : "in", ioB ? "out" : "in");

                valueString = StringHelper::Format("[%s] [%s] [%s]", toneString.c_str(), noiseString.c_str(), inoutString.c_str());
                break;
            }
            case 8: // Channel A - Amplitude (5-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0001'1111);
                break;
            case 9: // Channel B - Amplitude (5-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0001'1111);
                break;
            case 10:// Channel C - Amplitude (5-bit)
                valueString = StringHelper::Format("0x%02X", value & 0b0001'1111);
                break;
            case 11:// Envelope period - fine (8-bit)
                break;
            case 12:// Envelope period - coarse (8-bit)
                break;
            case 13:// Envelope shape/cycle
            {
                uint8_t holdValue = value & 0b0000'0001;
                uint8_t altValue = (value & 0b0000'0010) >> 1;
                uint8_t attValue = (value & 0b0000'0100) >> 2;
                uint8_t contValue = (value & 0b0000'1000) >> 3;

                valueString = StringHelper::Format("Hold: 0x%02X; Alt:0x%02X; Att: 0x%02X; Cont: 0x%02X", holdValue, altValue, attValue, contValue);

                break;
            }
            case 14://I/O Port A data store (8-bit)
                break;
            case 15://I/O Port B data store (8-bit)
                break;
        };
    }
    else if (ayRegister == 0xFE || ayRegister == 0xFF) // Non-standard Turbo-Sound card use
    {
        switch (ayRegister)
        {
            case 254:   // Select AY1 chip
                break;
            case 255:   // Select AY0 chip
                break;
        };
    }

    if (valueString.length() > 0)
        result = StringHelper::Format("%s: %s", dataString.c_str(), valueString.c_str());
    else
        result = dataString;

    return result;
}

std::string PortDecoder_Spectrum128::Dump_FFFD_value(uint8_t value)
{
    static const char* AYRegisterNames[] =
    {
        "[Reg]  R0 - Channel A - fine tune",        // R0
        "[Reg]  R1 - Channel A - coarse tune",      // R1
        "[Reg]  R2 - Channel B - fine tune",        // R2
        "[Reg]  R3 - Channel B - coarse tune",      // R3
        "[Reg]  R4 - Channel C - fine tune",        // R4
        "[Reg]  R5 - Channel C - coarse tune",      // R5
        "[Reg]  R6 - Noise period",                 // R6
        "[Reg]  R7 - Mixer Control Enable",         // R7
        "[Reg]  R8 - Channel A - Amplitude",        // R8
        "[Reg]  R9 - Channel B - Amplitude",        // R9
        "[Reg]  R10 - Channel C - Amplitude",       // R10
        "[Reg]  R11 - Envelope period - fine",      // R11
        "[Reg]  R12 - Envelope period - coarse",    // R12
        "[Reg]  R13 - Envelope shape",              // R13
        "[Reg]  R14 - I/O Port A data store",       // R14
        "[Reg]  R15 - I/O Port B data store"        // R15
    };

    std::string result;

    if (value <= 15) // Documented AY-8910/8912 command registers
    {
        result = AYRegisterNames[value];
    }
    else if (value == 0xFE || value == 0xFF) // Non-standard Turbo-Sound card use
    {
        if (value == 0xFE)
            result = "TurboSound AY1 chip select";
        if (value == 0xFF)
            result = "TurboSound AY0 chip select";
    }
    else
    {
        result = StringHelper::Format("Invalid AY control register: %d", value);
    }

    return result;
}

/// endregion </Debug information>