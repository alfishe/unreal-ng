#include "stdafx.h"

#include "common/modulelogger.h"

#include "emulator/io/joystick/joystick.h"
#include "portdecoder_pentagon128.h"

#include "common/collectionhelper.h"
#include "common/stringhelper.h"
#include "emulator/sound/soundmanager.h"
#include "cassert"

#include <iterator>

namespace
{
// The #FE row of the Pentagon decode table (pentagonPortMasksMatches below, checked there): an IN on an even address
// of the #7FFD decode is the ULA's
constexpr uint8_t kFeRuleIndex = 3;
}  // namespace

/// region <Constructors / Destructors>

PortDecoder_Pentagon128::PortDecoder_Pentagon128(EmulatorContext* context) : PortDecoder(context)
{
    
    // Initialize screen pointer from context
    if (_context != nullptr)
    {
        _screen = _context->pScreen;
    }
    else
    {
        // If context is null, we can't initialize screen
        _screen = nullptr;
    }
}

PortDecoder_Pentagon128::~PortDecoder_Pentagon128()
{
    MLOGDEBUG("PortDecoder_Pentagon128::~PortDecoder_Pentagon128()");
}

/// endregion </Constructors / Destructors>

/// region <Interface methods>

// See: https://zx-pk.ru/archive/index.php/t-11295.html - Pentagon 128K ROM pages
void PortDecoder_Pentagon128::reset()
{
    // Pentagon ROM pages
    // 0 - Service <-- Set after reset
    // 1 - TR_DOS
    // 2 - SOS128
    // 3 - SOS48

    // Explicitly reset port states to ensure consistent reset behavior
    EmulatorState& state = _context->emulatorState;
    state.p7FFD = 0x00;     // Reset port 0x7FFD to default (Screen 0, RAM bank 0, ROM 0, paging enabled)
    state.pBFFD = 0x00;     // Reset AY register select port
    state.pFFFD = 0x00;     // Reset AY data port
    state.pFE = 0xFF;       // Reset ULA port (border white, no sound)
    state.border_attr = 0x07;  // Sync border_attr with pFE bits 0-2 (white)

    // Set default 120K memory pages
    Memory& memory = *_context->pMemory;
    memory.SetROMPage(2);           // Pentagon 128K: ROM0 - service; ROM1 - TR-DOS; ROM2 - 128K; ROM3 - 48K
    memory.SetRAMPageToBank1(5);
    memory.SetRAMPageToBank2(2);
    memory.SetRAMPageToBank3(0);

    // Reset memory paging lock latch

    // Explicitly force screen to SCREEN_NORMAL before port update
    // This is necessary because Port_7FFD_Out has an optimization that skips screen switching
    // if the screen number hasn't changed (0x00 -> 0x00), but during reset we need to ensure
    // the hardware screen state matches the port state regardless
    _screen->SetActiveScreen(SCREEN_NORMAL);

    // Set default memory paging state: RAM bank: 0; Screen: Normal (bank 5); ROM bank: 0; Disable paging: No
    Port_7FFD_Out(0x7FFD, 0x00, 0x0000);
}

uint8_t PortDecoder_Pentagon128::DecodePortIn(uint16_t port, uint16_t pc)
{
    // The IDE board decodes first (UnrealSpeccy io.cpp order)
    if (uint8_t ideValue = 0xFF; TryIdePortIn(port, pc, ideValue))
        return ideValue;

    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_IN;
    /// endregion </Override submodule>

    uint8_t result = 0xFF;
    DecodeResult decoded = decodePortEx(port);
    uint16_t decodedPort = decoded.port;
    PortDecodeDisposition disp;
    disp.decodeRuleIndex = decoded.ruleIndex;

    // Reset decoded flag before processing
    _lastPortDecoded = false;

    // GS host mailbox (#33/#B3/#BB): decodePortEx resolves these
    // unconditionally (it stays a pure, card-independent address->rule
    // mapper - the port tracer's introspection needs #33 to always name the
    // GS row regardless of live card state), but no port handler is ever
    // registered for them unless a card is actually fitted ([SOUND] GSType).
    // Live dispatch steps the GS row aside here instead: #33 also satisfies
    // the BDI fallback pattern (the same shape as #1F/#3F/#5F/#7F), so
    // re-deriving it directly from the raw port - rather than just zeroing
    // decodedPort - lets a card-less Pentagon with TR-DOS active keep #33 as
    // an access route to the WD1793 track register (#3F), exactly as it
    // would if the GS rows didn't exist in the table at all. Must run BEFORE
    // the Beta128/CF_TRDOS gate below so a fallback-resolved FDC port is
    // still subject to that gate.
    if (IsGsPort(decodedPort) && !(_context->pSoundManager && _context->pSoundManager->getGeneralSound()))
    {
        DecodeResult bdi = TryBdiFallback(port);
        decodedPort = bdi.port;
        disp.decodeRuleIndex = bdi.ruleIndex;
    }

    // Beta128 FDC ports (#1F/#3F/#5F/#7F/#FF) are decoded by the disk interface
    // only while the TR-DOS ROM is paged in (CF_TRDOS, maintained by the M1 fetch
    // hook in Z80Step: executing from $3Dxx pages DOS in, leaving the ROM area
    // >= $4000 pages it out). With TR-DOS inactive the FDC is off the bus: the
    // read stays undecoded, so Z80::in() serves the floating bus (the VRAM byte
    // under the video fetch) on these odd ports instead of FDC status.
    // Matches the original UnrealSpeccy: io.cpp gates the whole WD93 block on
    // CF_DOSPORTS, which memory.cpp set_banks() raises exactly when CF_TRDOS
    // is set for the Pentagon memory model.
    bool betaGateTriggered = IsBeta128Port(decodedPort) && !(_context->emulatorState.flags & CF_TRDOS);
    if (betaGateTriggered)
    {
        decodedPort = 0x0000; // FDC not on the bus: leave the port undecoded
    }

    // #7FFD is a write-only latch: nothing answers its read (UnrealSpeccy io.cpp has no #7FFD read on the Pentagon
    // either). An even address of its decode is the ULA's, A0 = 0 (the keyboard and EAR); an odd one is nobody's
    if (decodedPort == 0x7FFD)
    {
        const bool even = (port & 0x0001) == 0;
        decodedPort = even ? 0x00FE : 0x0000;
        disp.decodeRuleIndex = even ? kFeRuleIndex : PortTraceRule::kNoMatch;
    }

    // Full-decode low-byte claim override (see portdecoder.h): a registered
    // card owns this cycle, so the motherboard decode stands down instead of
    // double-delivering into paging or AY state (the observer was already
    // serviced by the Z80 I/O funnel tap; its cached read value is returned so
    // the trace and direct callers see the card's bus value). isRead=true: a
    // registered-but-non-claiming low byte (e.g. #C6/#7E write-only address
    // latches) leaves decodedPort untouched, so the switch below falls
    // through to whatever the model would have answered (ULA/AY/paging) as
    // if the card were not attached.
    if (OverrideDecodeForFullDecodeClaim(port, decodedPort, disp, /*isRead*/ true))
    {
        result = GetCachedFullDecodeInValue(port);
        _lastPortDecoded = true; // the card drives the bus: no floating bus
    }

    uint8_t mouseReg = 0;
    if (decodedPort == 0x0000 && !disp.wasFullDecodeClaimed && (port & 0x00FF) == 0x001F &&
        IsKempstonJoystickFitted())
    {
        // Kempston joystick: the exact low byte #1F, only with the disk interface off the bus (a TR-DOS session
        // keeps #1F for the FDC: betaGateTriggered cleared decodedPort only outside it). Checked before the mouse,
        // whose standard decode also matches #xx1F when A9 is set
        result = Default_Port_KempstonJoystick_In();
        _lastPortDecoded = true;
        decodedPort = 0x001F;
        disp.wasHandledInline = true;
    }
    else if (decodedPort == 0x0000 && !disp.wasFullDecodeClaimed && IsPort_KempstonMouse(port, mouseReg))
    {
        // Kempston Mouse: only addresses no table rule claimed. The Beta128 #FF rule
        // needs the exact low byte 0xFF, so #xxDF always falls through to the mouse -
        // on Pentagon hardware nothing else decodes it (the wide A2-A0=111 FDC
        // decode claiming #xxDF is a Scorpion trait, see TryBeta128MirrorPort)
        result = Default_Port_KempstonMouse_In(port, pc);
        _lastPortDecoded = true;
        decodedPort = port;
        disp.wasHandledInline = true;
    }
    else if (decodedPort != 0x0000)
    {
        switch (decodedPort)
        {
            case 0x00FE:
                // FE port must be passed as non-decoded since keyboard handler uses it
                result = Default_Port_FE_In(port, pc);
                _lastPortDecoded = true;
                disp.wasHandledInline = true;
                break;
            default:
                // All ports registered with PortDecoder will be handled
                result = PeripheralPortIn(decodedPort);
                break;
        }
    }
    else if (DispatchSelfDecodingIn(port, result))
    {
        // Self-decoding peripheral (SoundDrive mode 1 or 2 - see
        // DecodePortOut for the full rationale) claimed the raw port: mode 2
        // (#F1/#F3/#F9/#FB) never matched the static table at all, mode 1
        // (#0F/#1F/#4F/#5F) only reaches here once the Beta128 gate above
        // already declined it
        decodedPort = port;
        _lastPortDecoded = true;
    }
    else if (betaGateTriggered)
    {
        disp.wasBeta128Gated = true;
    }
    disp.decodedPort = decodedPort;
    disp.wasDecoded = _lastPortDecoded;

    /// region <Debug logging>
    if (_logger && _logger->GetLevel() <= LoggerLevel::LogInfo)
    {
        // Treat all FE ports as one for logging purposes
        uint16_t logPort = ((port & 0x00FE) == 0x00FE) ? 0x00FE : port;

        // Check if port was not explicitly muted
        if (!key_exists(_loggingMutePorts, logPort))
        {
            // Determine RAM/ROM page where code executed from
            MLOGINFO("[In] [PC:%04X%s] Port: %02X; Value: %02X", pc, GetPCAddressLocator(pc).c_str(), port, result);
        }
    }
    /// endregion </Debug logging>

    // Universal handler for breakpoints, tracking, analyzers
    // Universal handler must receive the raw port address (as seen by the Z80),
    // not the decoded one - otherwise port breakpoints set on raw addresses never match
    // (e.g. IN A,($00) decodes to $00FE and would bypass a breakpoint on port $00)
    OnPortInComplete(port, result, pc, disp);

    return result;
}

void PortDecoder_Pentagon128::DecodePortOut(uint16_t port, uint8_t value, uint16_t pc)
{
    // The IDE board decodes first (UnrealSpeccy io.cpp order)
    if (TryIdePortOut(port, value, pc))
        return;

    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    DecodeResult decoded = decodePortEx(port);
    uint16_t decodedPort = decoded.port;
    PortDecodeDisposition disp;
    disp.decodeRuleIndex = decoded.ruleIndex;

    // Same GS card-presence gate as DecodePortIn (BDI fallback re-derived
    // from the raw port, must run before the Beta128/CF_TRDOS gate below) -
    // see its comment.
    if (IsGsPort(decodedPort) && !(_context->pSoundManager && _context->pSoundManager->getGeneralSound()))
    {
        DecodeResult bdi = TryBdiFallback(port);
        decodedPort = bdi.port;
        disp.decodeRuleIndex = bdi.ruleIndex;
    }

    // Same TR-DOS gate as DecodePortIn: with the FDC off the bus its registers
    // cannot be written - hardware would silently ignore the OUT
    bool betaGateTriggered = IsBeta128Port(decodedPort) && !(_context->emulatorState.flags & CF_TRDOS);
    if (betaGateTriggered)
    {
        decodedPort = 0x0000; // FDC not on the bus: drop the write (unless a
                               // self-decoding peripheral claims it below)
    }

    // Full-decode low-byte claim override (see portdecoder.h): a registered
    // card owns this cycle, so the motherboard dispatch stands down instead
    // of double-delivering the write into paging or AY state (the observer
    // was already serviced by the Z80 I/O funnel tap). isRead=false: a write
    // always stands the model decode down for a registered low byte.
    OverrideDecodeForFullDecodeClaim(port, decodedPort, disp, /*isRead*/ false);

    if (decodedPort != 0x0000)
    {
        disp.wasDecoded = true;
        switch (decodedPort)
        {
            case 0x00FE:
                Default_Port_FE_Out(decodedPort, value, pc);
                disp.wasHandledInline = true;
                break;
            case 0x7FFD:
                // A fitted self-decoding card (Soundrive mode 2: #F1/#F9) that claims an address of this decode
                // takes the write: the card changes the base decode only while it is fitted
                if (DispatchSelfDecodingOut(port, value))
                {
                    decodedPort = port;
                    disp.decodeRuleIndex = PortTraceRule::kNoMatch;
                    break;
                }
                Port_7FFD_Out(decodedPort, value, pc);
                // The ULA decodes A0 alone: an even address of the #7FFD decode (#7FFC) is its write too
                // (UnrealSpeccy io.cpp: the intro to Navy SEALs by rst7 writes #FC to both)
                if ((port & 0x0001) == 0)
                    Default_Port_FE_Out(0x00FE, value, pc);
                disp.wasHandledInline = true;
                break;
            default:
                // All ports registered with PortDecoder will be handled
                PeripheralPortOut(decodedPort, value);
                break;
        }
    }
    else if (DispatchSelfDecodingOut(port, value))
    {
        // Self-decoding peripheral (SoundDrive mode 1 or 2) claimed the raw
        // port. Mode 2 (#F1/#F3/#F9/#FB) is a completely separate address
        // family from Beta128 and never matched the static table above at
        // all; mode 1 (#0F/#1F/#4F/#5F - Covox::PORT_*_MODE1) aliases into
        // the wide Beta128 mirror decode and only reaches here once the gate
        // above has already decided TR-DOS isn't claiming the address -
        // matching the reference decoders (pentevo/Unreal io.cpp: `conf.
        // sound.sd && (port & 0xAF) == 0x0F`; Xpeccy soundrive.c
        // SDRV_105_1/SDRV_105_2, tried from one shared dispatch point after
        // each machine's own FDC-precedence gate).
        decodedPort = port;
        disp.wasDecoded = true;
    }
    else if (betaGateTriggered)
    {
        disp.wasBeta128Gated = true;
    }
    disp.decodedPort = decodedPort;

    /// region <Debug logging>
    if (_logger && _logger->GetLevel() <= LoggerLevel::LogInfo)
    {
        // Check if port was not explicitly muted
        if (!key_exists(_loggingMutePorts, decodedPort))
        {
            // Determine RAM/ROM page where code executed from
            MLOGINFO("[Out] [PC:%04X%s] Port: %04X; Decoded port: %04X; Value: %02X", pc, GetPCAddressLocator(pc).c_str(), port, decodedPort, value);
        }
    }
    /// endregion </Debug logging>

    // Universal handler for breakpoints, tracking, analyzers
    // Must receive the raw port address (as seen by the Z80), not the decoded one,
    // so that port breakpoints set on raw addresses match correctly
    OnPortOutComplete(port, value, pc, disp);
}

/// Actualize port(s) state according selected RAM page (a page mapped from outside, e.g. a debugger's slot 3)
/// Note: Pentagon 128K has 8 RAM pages (16KiB each): #7FFD bits [0:2]
/// \param page Page number [0..7]
void PortDecoder_Pentagon128::SetRAMPage(uint8_t page)
{
    if (page > 7)
    {
        MLOGERROR("PortDecoder_Pentagon128::SetRAMPage - Invalid RAM page number %d, only pages 0-7 fit #7FFD", page);
    }

    // Only bits [0:2]: the rest of a larger page number landed on the screen, ROM and lock bits
    uint8_t portValue = _state->p7FFD & 0b1111'1000;
    portValue = portValue | (page & 0b0000'0111);
    _state->p7FFD = portValue;  // keeps screen, ROM and the lock bit
}

void PortDecoder_Pentagon128::SetROMPage(uint8_t page)
{
    if (page > 3)
    {
        MLOGERROR("PortDecoder_Pentagon128::SetROMPage - Invalid ROM page number %d", page);
    }

    _memory->SetROMPage(page, false);
}

/// endregion </Interface methods>

/// region <Helper methods>

bool PortDecoder_Pentagon128::IsPort_FE(uint16_t port)
{
    //    Pentagon 128K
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

bool PortDecoder_Pentagon128::IsPort_7FFD(uint16_t port)
{
    //    Pentagon 128K
    //    Port: #7FFD
    //    Match pattern: 0xxxxxxx xxxxxx0x (A15=0, A1=0)
    //    Full pattern:  01111111 11111101
    //    The additional memory features of the Pentagon 128K are controlled by writes to port 0x7ffd.
    //    The board decodes A15 and A1 only (UnrealSpeccy io.cpp: A1 = 0, then A15 = 0). A fitted Soundrive in mode 2
    //    (#F1/#F9, also A15=0 A1=0) takes those writes itself: see DecodePortOut
    static const uint16_t port_7FFD_full    = 0b0111'1111'1111'1101;
    static const uint16_t port_7FFD_mask    = 0b1000'0000'0000'0010;  // A15, A1
    static const uint16_t port_7FFD_match   = 0b0000'0000'0000'0000;  // A15=0, A1=0

    // Compile-time check
    static_assert((port_7FFD_full & port_7FFD_mask) == port_7FFD_match && "Mask pattern incorrect");

    bool result = (port & port_7FFD_mask) == port_7FFD_match;

    return result;
}

bool PortDecoder_Pentagon128::IsPort_BFFD(uint16_t port)
{
    //    Pentagon 128K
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

bool PortDecoder_Pentagon128::IsPort_FFFD(uint16_t port)
{
    //    Pentagon 128K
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

/// Whether a decoded port value belongs to the Beta128 FDC register set.
/// #1F - WD1793 status/command, #3F - track, #5F - sector, #7F - data,
/// #FF - Beta128 system register
// IsBeta128Port() hoisted into the base PortDecoder (shared Beta-128 session gating)

uint16_t PortDecoder_Pentagon128::decodePort(uint16_t port)
{
    return decodePortEx(port).port;
}

/// Table-based decode with rule attribution: returns both the resolved port and
/// the index of the mask/match rule that fired (for the port trace recorder)
// Pentagon decode table. File-scope so decodePortEx() and
// getPortTraceDecodeRules() share the single authoritative copy.
static constexpr PortMatch const pentagonPortMasksMatches[] =
{
        // ------- Mask ------ , ------- Match ------ . - Port -
        { 0b1100'0000'0000'0010, 0b1100'0000'0000'0000, 0xFFFD },   // AY #FFFD         Match value: (0xF000)
        { 0b1100'0000'0000'0010, 0b1000'0000'0000'0000, 0xBFFD },   // AY #BFFD         Match value: (0x8000)
        { 0b1000'0000'0000'0010, 0b0000'0000'0000'0000, 0x7FFD },   // Mem #7FFD        A15=0, A1=0 (a fitted Soundrive takes #F1/#F9)
        { 0b0000'0000'0000'0001, 0b0000'0000'0000'0000, 0x00FE },   // Sys $00FE        Match value: (0x0000)

        // COVOX/SOUNDRIVE (#F1/#F3/#F9/#FB mode 2, #0F/#1F/#4F/#5F mode 1) is
        // NOT in this table: Covox is a self-decoding PortDevice
        // (tryClaimOut/In), tried via DispatchSelfDecodingOut/In() from
        // DecodePortOut/In() once the arms above have declined the raw port.
        // See Covox::PORT_LEFT_A_MODE1's doc for why it lives outside the
        // exact-address dispatch map entirely.

        // General Sound host ports (GS design §6): full low-byte decode, any
        // A15-A8 mirror resolves to the canonical device key (Unreal io.cpp
        // dispatches the same family: #33 exact, #B3/#BB with bit3 masked).
        // Must precede the Beta128 row below: #B3/#BB carry bits 7,1,0 - the
        // same set as its #xxFF mask 0x83
        { 0b0000'0000'1111'1111, 0b0000'0000'1011'0011, 0x00B3 },   // GS #00B3 data
        { 0b0000'0000'1111'1111, 0b0000'0000'1011'1011, 0x00BB },   // GS #00BB command/status
        { 0b0000'0000'1111'1111, 0b0000'0000'0011'0011, 0x0033 },   // GS #0033 reset/NMI

        // Beta128 #FF system register: the full low byte must equal 0xFF. The partial
        // A7/A1/A0 mask (0x83) used earlier also claimed #xxF7 - the ATM window port
        // and the TR-DOS 5.04T machine-probe address. The probe's RAM-relocated
        // thunk (OUT (C),A with BC=#FFF7) then fed its data bytes to the FDC system
        // register, and any byte with bit2 clear raised the active-low RESET
        // mid-command, wedging disk boots (nedodem2.trd's LOAD loop sends 0x40..0x43).
        // Real hardware keeps them apart: the Pentagon-1024 decoder documents
        // "A3=0 in 0xF7 distinguishes from 0xFF Beta128 system port", ATM710 routes
        // #xxF7 to its window registers. Every mirror form software actually uses
        // carries the exact low byte: OUT (#FF),A rides A on A15-A8 and OUT (C),A
        // holds C=#FF - see scorpionports_test's 0x18FF case.
        { 0b0000'0000'1111'1111, 0b0000'0000'1111'1111, 0x00FF },   // Beta128 #00FF    Match: full low byte 0xFF
        //{ 0b0000'0000'1001'1111, 0b0000'0000'0000'0011, 0x001F },   // Beta128 #001F    Match value: (131, 0x0083)
        //{ 0b0000'0000'1001'1111, 0b0000'0000'0000'0011, 0x003F },   // Beta128 #003F    Match value: (131, 0x0083)
        //{ 0b0000'0000'1001'1111, 0b0000'0000'0000'0011, 0x005F },   // Beta128 #005F    Match value: (131, 0x0083)
        //{ 0b0000'0000'1001'1111, 0b0000'0000'0000'0011, 0x007F },   // Beta128 #007F    Match value: (131, 0x0083)
};
static_assert(pentagonPortMasksMatches[kFeRuleIndex].resolvedPort == 0x00FE, "kFeRuleIndex names the #FE row");

DecodeResult PortDecoder_Pentagon128::decodePortEx(uint16_t port)
{
    DecodeResult result;

    static constexpr size_t const elements = sizeof(pentagonPortMasksMatches) / sizeof(PortMatch);

    /// region <Full resolving>
    bool matchResult;
    for (size_t i = 0; i < elements; i++)
    {
        const PortMatch& item = pentagonPortMasksMatches[i];
        matchResult = (port & item.mask) == item.match;
        if (matchResult)
        {
            result.port = item.resolvedPort;
            result.ruleIndex = static_cast<uint8_t>(i);
            break;
        }
    }
    /// endregion </Full resolving>

    if (result.port == 0x0000)
    {
        DecodeResult bdi = TryBdiFallback(port);
        if (bdi.port != 0x0000)
            result = bdi;
    }

    return result;
}

/// BDI fallback (#1F/#3F/#5F/#7F): a partial decode - port & 0x83 == 0x03 -
/// resolved to the canonical FDC register via bits 6-5. Extracted out of
/// decodePortEx so live dispatch (DecodePortIn/Out) can re-derive it on
/// its own: decodePortEx stays a pure, card-independent address->rule
/// mapper (the port tracer's introspection needs that address #33 always
/// names the GS row, rule-attribution-wise, regardless of whether a card
/// happens to be fitted right now), while live dispatch needs the GS row to
/// step aside for this fallback when no card claims it - see the GS
/// card-presence gate in DecodePortIn/Out for why.
DecodeResult PortDecoder_Pentagon128::TryBdiFallback(uint16_t port)
{
    DecodeResult result;

    static constexpr const uint8_t portsMask  = 0b1000'0011;    // 0x83 (131)
    static constexpr const uint8_t portsMatch = 0b0000'0011;    // 0x03 (3)
    if ((port & portsMask) == portsMatch)
    {
        result.port = (port & 0b0110'0000) | 0b0001'1111;
        result.ruleIndex = PortTraceRule::kBdiFallback;
    }

    return result;
}

/// Export the decode table for self-describing port traces (the BDI #1F/#3F/#5F/#7F
/// fallback is positional logic, not a mask rule, and is reported per event via
/// PortTraceRule::kBdiFallback instead)
uint8_t PortDecoder_Pentagon128::TraceRuleIndexOf(uint16_t resolvedPort)
{
    for (size_t i = 0; i < std::size(pentagonPortMasksMatches); i++)
        if (pentagonPortMasksMatches[i].resolvedPort == resolvedPort)
            return static_cast<uint8_t>(i);
    return PortTraceRule::kNoMatch;
}

uint8_t PortDecoder_Pentagon128::TraceRuleCount()
{
    return static_cast<uint8_t>(std::size(pentagonPortMasksMatches));
}

std::vector<PortTraceDecodeRule> PortDecoder_Pentagon128::getPortTraceDecodeRules() const
{
    std::vector<PortTraceDecodeRule> rules;
    for (const PortMatch& item : pentagonPortMasksMatches)
    {
        rules.push_back({item.mask, item.match, item.resolvedPort});
    }
    return rules;
}

/// endregion <Helper methods>

/// Port #7FFD (Memory) handler
/// \param value
void PortDecoder_Pentagon128::Port_7FFD_Out(uint16_t port, uint8_t value, uint16_t pc)
{
    /// region <Override submodule>
    static const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT;
    /// endregion </Override submodule>

    EmulatorState& state = _context->emulatorState;
    Memory& memory = *_context->pMemory;

    // Locked (bit 5 of the accepted value): the whole write is ignored until
    // reset, screen bit included, and the latch keeps the locking value
    if (IsPagingLocked())
        return;

    uint8_t screenNumber = (value & 0b0000'1000) >> 3;  // Bit 3: 0 = Normal (Bank 5), 1 = Shadow (Bank 7)

    // Capture previous screen selection before p7FFD is updated below
    uint8_t prevScreenNumber = (_state->p7FFD & 0b00001000) >> 3;

    // Cache out port value in state. Must happen before UpdateZ80Banks(): the bank
    // update reads p7FFD to select the ROM/RAM pages
    state.p7FFD = value;

    switchRAMPage(value);   // Separate virtual method is used to unify 128k and 512k behavior

    // Bank0 mapping is CF_TRDOS-aware (matches the original set_banks()): while a
    // TR-DOS session is active the DOS/SYS ROM stays mapped - bit 4 only selects
    // between them. The regular Pentagon 128K/48K ROM pair (pages 2/3) is mapped
    // only when no TR-DOS session is active. UpdateZ80Banks() also re-arms the
    // CF_SETDOSROM / CF_LEAVEDOS* session flags consumed by the Z80Step paging trap
    memory.UpdateZ80Banks();

    // Detect if screen switch requested. Do not switch screen if state not changed
    if (prevScreenNumber != screenNumber && _screen != nullptr)
    {
        SpectrumScreenEnum screen = screenNumber ? SCREEN_SHADOW : SCREEN_NORMAL;
        _screen->SetActiveScreen(screen);
    }
    else if (_screen == nullptr)
    {
        MLOGWARNING("Port_7FFD_Out: Screen pointer is null, cannot switch screen");
    }

    /// region <Debug logging>

    // Check if port was not explicitly muted
    if (!key_exists(_loggingMutePorts, port))
    {
        MLOGDEBUG(DumpPortValue(0x7FFD, port, value, pc, Dump_7FFD_value(value).c_str()));
    }

    /// endregion </Debug logging>
}

void PortDecoder_Pentagon128::UpdateModelMemoryBanks()
{
    // p7FFD always holds the accepted value (a locked port ignores writes),
    // so it describes the mapping, locked or not
    switchRAMPage(_context->emulatorState.p7FFD);
}

/// Pentagon 128k RAM page switching. Uses only 8 pages [0..7] via port #7FFD bits [0..2]
void PortDecoder_Pentagon128::switchRAMPage(uint8_t value)
{
    Memory& memory = *_context->pMemory;

    uint8_t bankRAM = value & 0b0000'0111;              // Bits [0:2]
    memory.SetRAMPageToBank3(bankRAM);
}

/// endregion </Helper methods>

/// region <Debug information>

std::string PortDecoder_Pentagon128::Dump_7FFD_value(uint8_t value)
{
    uint8_t bankRAM = value & 0b0000'0111;
    uint8_t screenNumber = (value & 0b0000'1000) >> 3;  // 0 = Normal (Bank 5), 1 = Shadow (Bank 7)
    uint8_t romPage = (value & 0b0001'0000) >> 4;
    bool isPagingDisabled = value & 0b0010'0000;

    std::string result = StringHelper::Format("RAM page3 (C000-FFFF) bank: %d; Screen: %d; ROM: %d; #7FFD lock: %d", bankRAM, screenNumber, romPage, isPagingDisabled);

    return result;
}

std::string PortDecoder_Pentagon128::Dump_BFFD_value(uint8_t value)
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
            case 0xFE:   // Select AY1 chip
                break;
            case 0xFF:   // Select AY0 chip
                break;
        };
    }

    if (valueString.length() > 0)
        result = StringHelper::Format("%s: %s", dataString.c_str(), valueString.c_str());
    else
        result = dataString;

    return result;
}

std::string PortDecoder_Pentagon128::Dump_FFFD_value(uint8_t value)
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
        result = "[Reg] Unknown register write";
    }

    return result;
}

/// endregion </Debug information>

bool PortDecoder_Pentagon128::IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister) const
{
    return Default_IsPort_KempstonMouse(port, outRegister);
}