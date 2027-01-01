#include "debugger/ttd/atm/ttdatm2kbc.h"
#include "stdafx.h"
#include "portdecoder_atm710.h"

#include <cstring>
#include "loaders/snapshot/snapshotcapture.h"

#include <algorithm>

#include "debugger/ttd/atm/ttdatmiobus.h"
#include "debugger/ttd/atm/ttdatmpaging.h"

#include "common/modulelogger.h"
#include "emulator/cpu/core.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/atm/atm710turbooverlay.h"
#include "emulator/memory/memory.h"
#include "emulator/video/screen.h"
#include "emulator/sound/soundmanager.h"
#include "common/stringhelper.h"

/// region <Constructors / Destructors>

PortDecoder_ATM710::PortDecoder_ATM710(EmulatorContext* context) : PortDecoder_ATM710(context, true)
{
}

PortDecoder_ATM710::PortDecoder_ATM710(EmulatorContext* context, bool v710Board)
    : PortDecoder(context), _v710Board(v710Board)
{
    // Its snapshot view exists while the window map is a Spectrum 128K (the ATM3 and the ATM450 inherit it)
    SetSnapshotCapturePolicy(&snapshot::WindowMapCapture::Instance());
    _context = context;
    _state = &context->emulatorState;
    _memory = context->pMemory;
    _screen = context->pScreen;
    _keyboard = context->pKeyboard;

    if (v710Board)
    {
        // The v7.xx board's keyboard controller socket: its real firmware answers IN #FE
        _kbc = std::make_unique<Atm2Kbc>(context);
        _kbc->SetNativePort([this](uint16_t port) { return Default_Port_FE_In(port, 0); });
        std::string error;
        if (!ReloadKeyboardController(error))
            MLOGWARNING("PortDecoder_ATM710: %s - no keyboard controller, #FE reads the matrix", error.c_str());
    }
}

bool PortDecoder_ATM710::ReloadKeyboardController(std::string& error)
{
    if (!_kbc)
    {
        error = "this board has no keyboard controller socket";
        return false;
    }
    // A firmware change is a new chip in the socket: the network refit plugs the peer in again
    _kbc->SetSerialPeer(nullptr);
    if (_keyboard && _keyboard->GetPs2Sink() == _kbc.get())
        _keyboard->SetPs2Sink(nullptr);
    const auto firmware = static_cast<Atm2Kbc::Firmware>(_context->config.atm.kbc_firmware);
    const bool loaded = _kbc->Load(firmware, _context->config.atm.kbc_rom_path, error);
    if (!loaded)
        _kbc->Load(Atm2Kbc::Firmware::None, "", error);
    if (_kbc->Present())
    {
        if (_keyboard)
            _keyboard->SetPs2Sink(_kbc.get());   // the host's PC keys reach its keyboard lines
    }
    return loaded;
}

PortDecoder::NetworkCapabilities PortDecoder_ATM710::DescribeNetwork()
{
    // ZX-Bus cards fit; with the v7.xx keyboard controller (firmware 3.1 and
    // later) its RS-232 is the machine's own serial port, away from #xxEF:
    // a ZX-WiFi card fits beside it
    NetworkCapabilities caps;
    if (_v710Board)
        caps.internalIo = [this](IIoBusDevice* device, bool attach) {
            if (attach)
                AttachIoDevice(device);
            else
                DetachIoDevice(device);
        };
    if (_kbc)
    {
        Atm2Kbc* socket = _kbc.get();
        caps.reloadFirmware = [this](std::string& error) { return ReloadKeyboardController(error); };
        caps.attachSerialPeer = [socket](ISerialPeer* peer) { socket->SetSerialPeer(peer); };   // detach works for any firmware
    }
    Atm2Kbc* kbc = GetKeyboardController();
    const Atm2Kbc::FirmwareInfo* info = kbc ? Atm2Kbc::Info(kbc->GetFirmware()) : nullptr;
    if (info && info->serialPort)
    {
        caps.serialPort = NetworkCapabilities::SerialPort::Atm2Kbc;
        caps.firmware = info->name;
        caps.serialBaud = [kbc]() { return kbc->SerialBaud(); };
        // NedoOS's ESPNET firmware is built for 38400 on this port ("ATM2COM"):
        // the controller's receive keeps up with it, not with 115200
        caps.espBaud = 38400;
    }
    return caps;
}

void PortDecoder_ATM710::OnFrameEnd()
{
    if (_kbc)
        _kbc->OnFrameEnd();
}

PortDecoder_ATM710::~PortDecoder_ATM710()
{
    // Core::Release deletes the keyboard before the decoder and clears pKeyboard first: the cached _keyboard
    // may be freed already, the context's pointer says whether it is still there (as the other decoders do)
    Keyboard* keyboard = _context->pKeyboard;
    if (_kbc && keyboard && keyboard->GetPs2Sink() == _kbc.get())
        keyboard->SetPs2Sink(nullptr);
    if (_turboRamWaitsInstalled && _context->pCore)
        _context->pCore->RemoveBusOverlay(_turboRamOverlay.get());
    MLOGDEBUG("PortDecoder_ATM710::~PortDecoder_ATM710()");
}

/// endregion </Constructors / Destructors>

/// region <Interface methods>

void PortDecoder_ATM710::reset()
{
    // The keyboard controller's RST is on the board's reset line, so is the INTERNAL I/O connector's RS
    if (_kbc)
        _kbc->BoardReset();
    for (IIoBusDevice* device : _ioDevices)
        device->Reset();


    _state->p7FFD = 0x00;
    _state->pEFF7 = 0x00;

    // Palette RAM back to the standard ZX preset (xpeccy vid_reset() /
    // zx_set_pal()), bright-border latch off (aFF77 is deliberately kept -
    // see below)
    _state->atm.InitPalette();

    // FF77 / pFFF7 state is deliberately NOT touched here: the boot defaults
    // are mode-dependent and applied by ApplyBootROMDefaults() right after this
    // (mirroring the original reset(mode) ATM block). The original's pFF77
    // bit0 memswap side effect is not emulated - see Port_FF77_Out.

    // Base clock until pFF77 says otherwise. ApplyBootROMDefaults runs right
    // after this and routes through Port_FF77_Out -> updateTurboMode(), so the
    // boot clock is derived from the actual latch rather than asserted here.
    // next_z80_frequency_multiplier is deliberately NOT touched: it belongs to
    // the host speed control (see updateTurboMode)
    _state->hw_turbo_ratio = 1;
}

void PortDecoder_ATM710::ApplyBootROMDefaults(ROMModeEnum mode)
{
    // Port of the original reset(mode) ATM block (Unreal Speccy z80.cpp):
    // RM_DOS installs the TR-DOS memory-manager defaults, every other mode
    // disables the manager entirely - PEN off means all four windows read the
    // last ROM page (the ATM BIOS, which then drives FF77 itself during boot).
    if (mode == RM_DOS)
    {
        // aFF77: palette write gate off, TR-DOS ROM select, manager enabled
        // pFF77: video mode 3 (ZX compatible), INT gate on.
        // Routed through Port_FF77_Out so the video-mode / int_gate side
        // effects fire exactly like the original set_atm_FF77().
        Port_FF77_Out(0x4000 | 0x200 | 0x100, 0x80 | 0x40 | 0x20 | 3, 0x0000);

        // Both register sets (7FFD.4 = 0 / 1) start with the same mapping:
        // window 0 = sys/TR-DOS ROM pair, windows 1-3 = RAM 5/2/0
        _state->atm.pFFF7[0] = 0x0100 | 1;
        _state->atm.pFFF7[1] = 0x0200 | 5;
        _state->atm.pFFF7[2] = 0x0200 | 2;
        _state->atm.pFFF7[3] = 0x0200 | 0;
        _state->atm.pFFF7[4] = 0x0100 | 1;
        _state->atm.pFFF7[5] = 0x0200 | 5;
        _state->atm.pFFF7[6] = 0x0200 | 2;
        _state->atm.pFFF7[7] = 0x0200 | 0;

        // set_atm_FF77() ran set_banks() before pFFF7 was initialized; the
        // final mapping is rebuilt here (set_mode() runs set_banks() again in
        // the original reset sequence)
        updateMemoryBanks();
    }
    else
    {
        // Manager disabled, ~CPM active, video mode 0
        Port_FF77_Out(0x0000, 0x00, 0x0000);
    }
}

void PortDecoder_ATM710::EnterSpectrum128Paging(uint16_t pc)
{
    // The reset leaves the manager off (PEN = 0): every window reads the last ROM page, the ATM BIOS, and a snapshot's RAM is
    // not in the address space. Switch it on the way RM_DOS does (~CPM set: no forced TR-DOS; palette writes gated; video
    // mode 3, the ZX picture; INT gate on) and lay the windows out as a Spectrum 128K:
    //   #7FFD.4 = 0 (set 0): window 0 = the 128K BASIC's ROM pair (the system ROM when the DOS signal is up)
    //   #7FFD.4 = 1 (set 1): window 0 = the 48K BASIC's ROM pair (TR-DOS when the DOS signal is up)
    //   windows 1 and 2 = RAM 5 and 2, window 3 = RAM page from #7FFD (the FFF7 high bits are 0)
    // The pairs are where the model keeps its ROMs: pages 2 / 0 in the 64 KB ROM of the ATM710, 30 / 28 in the ATM3's.
    // The clock select (bit 3) is kept: Core::ResetKeepingClock put back the clock the machine ran at
    Port_FF77_Out(0x4000 | 0x200 | 0x100, static_cast<uint8_t>(0x80 | 0x40 | 0x20 | 3 | (_state->pFF77 & ATM_FF77_TURBO)), pc);
    uint16_t rom128 = 2;
    uint16_t rom48 = 0;
    if (_memory)
    {
        _memory->SetROM128k();
        rom128 = _memory->GetROMPage();
        _memory->SetROM48k();
        rom48 = _memory->GetROMPage();
    }
    for (unsigned set = 0; set < 8; set += 4)
    {
        _state->atm.pFFF7[set + 0] = static_cast<unsigned>(0x0100 | ((set ? rom48 : rom128) & 0xFE));
        _state->atm.pFFF7[set + 1] = 0x0200 | 5;
        _state->atm.pFFF7[set + 2] = 0x0200 | 2;
        _state->atm.pFFF7[set + 3] = 0x0000;
    }
    updateMemoryBanks();
}

bool PortDecoder_ATM710::FinishAutostartColdStart(uint16_t pc)
{
    // The TR-DOS cold start ($0000 -> $3C50 in every ATM2 ROM: BIOS 1.06 to 1.07.13) first looks for a resident in RAM
    // page 31 through its page select at $3CC5: #7FFD = #17, then #FFF7 = #E7 into window 3 of the #7FFD.4 = 1 set,
    // "RAM from #7FFD" over base 24 (#7FFD gives page bits 0-2 only: ATM2PORT.TXT MX_A; UnrealSpeccy, Xpeccy, ZXMAK2
    // and the ZX-Evo atm_pager.v agree). Only a found resident ends with page 0 selected again; without
    // one, every #7FFD page with bit 4 set lands in RAM 24-31 on 256 KB and up, while the picture stays in RAM 5 / 7
    // (and 1 / 3 for the ATM modes): Ball Quest's ATM version shows half of its EGA planes. The BIOS's own entry for
    // 128K programs is "SPECTRUM 128", whose menu enters TR-DOS without the resident probe; this is its paging
    EnterSpectrum128Paging(pc);
    return true;
}

uint16_t PortDecoder_ATM710::GetClockSelect() const
{
    // The autostart from the BIOS menu stands in for choosing an entry: TURBO ON there means 7 MHz, as the user's own
    // boot of the disk through the menu would run (owner report 2026-11-02: the autostart from the menu ran at 3.5 MHz)
    if (!(_state->pFF77 & ATM_FF77_TURBO) && BiosMenuTurbo())
        return ATM_FF77_TURBO;
    return _state->pFF77 & ATM_FF77_TURBO;
}

bool PortDecoder_ATM710::BiosMenuTurbo() const
{
    Memory* memory = _context->pMemory;
    if (!memory || !memory->HasDosRom())
        return false;
    const uint8_t* menu = memory->RAMPageAddress(2);
    const uint8_t* rom = memory->base_dos_rom + BIOS_MENU_ROM_OFFSET;
    if (!menu)
        return false;
    // The running menu keeps its variables and self-modified code inside the copy: 20-30 of its 2048 bytes differ from
    // the ROM (measured over its animation). Anything else in RAM 2 matches about 8 of them by chance
    unsigned differing = 0;
    for (uint16_t i = 0; i < BIOS_MENU_SIZE; i++)
        differing += menu[i] != rom[i] ? 1u : 0u;
    if (differing > BIOS_MENU_MAX_DIFFERING)
        return false;
    return menu[BIOS_MENU_TURBO_FLAG] != 0;
}

void PortDecoder_ATM710::RestoreClockSelect(uint16_t select)
{
    // Bit 3 of #FF77 is the clock alone: the video mode, VE1 and the INT gate stay as the reset left them
    const uint8_t turbo = static_cast<uint8_t>(select & ATM_FF77_TURBO);
    if ((_state->pFF77 & ATM_FF77_TURBO) == turbo)
        return;
    _state->pFF77 = static_cast<uint8_t>((_state->pFF77 & ~ATM_FF77_TURBO) | turbo);
    updateTurboMode();
}

void PortDecoder_ATM710::UpdateModelMemoryBanks()
{
    updateMemoryBanks();
}

uint8_t PortDecoder_ATM710::DecodePortIn(uint16_t port, uint16_t pc)
{
    // The IDE board decodes first (UnrealSpeccy io.cpp order)
    if (uint8_t ideValue = 0xFF; TryIdePortIn(port, pc, ideValue))
        return ideValue;

    uint8_t result = 0xFF;
    _lastPortDecoded = false;

    PortDecodeDisposition disp;

    // decodePort() MUST run before the claim override below: it canonicalizes
    // the Beta128 aliases (#xx1F/#xx3F/#xx5F/#xx7F -> #001F.. etc.) that
    // IsBeta128Port() inside the override matches by exact value. Passing the
    // raw port there would never match (e.g. #407F stays #407F), so the R6
    // session-arbitration exception would never fire and a MoonSound wave
    // claim on low byte #7F would steal every dirty-high-byte FDC data cycle
    // (#xx7F) - the actual cause of the 2048.scl boot regression this ordering fixes.
    uint16_t decodedPort = decodePort(port);

    // Full-decode low-byte claim override (see portdecoder.h): a registered
    // low-byte card (e.g. ZXM-MoonSound on #C4-#C7) owns this cycle, so the
    // motherboard's partial decode below must stand down. Without this, ATM's
    // A0-only #FE match and A15/A1-only #7FFD match steal the card's own
    // addr (#C4/#C6, A0=0) and data (#C5/#C7, A15=0) ports. isRead=true: a
    // registered-but-non-claiming port (e.g. #C6/#7E, write-only address
    // latches) falls through below and lets the real ULA answer instead of
    // handing back stale card cache.
    if (OverrideDecodeForFullDecodeClaim(port, decodedPort, disp, /*isRead*/ true))
    {
        result = GetCachedFullDecodeInValue(port);
        _lastPortDecoded = true;
        OnPortInComplete(port, result, pc, disp);
        return result;
    }

    // Port trace attribution (if-chain decoder: no mask/match table)
    disp.decodeRuleIndex = PortTraceRule::kNoTable;

    // Port #FE - keyboard, tape, border
    if (IsPort_FE(port))
    {
        // v7.xx boards: every read goes through the keyboard controller (it waits the Z80)
        result = _kbc ? _kbc->ReadPort(port) : Default_Port_FE_In(port, pc);
        _lastPortDecoded = true;
        disp.decodedPort = 0x00FE;
        disp.wasHandledInline = true;
    }
    // Port #FA (A2..A0 = 010): IORD' on the INTERNAL I/O connector - the device the #FB latch selects drives
    // the bus; with none, the bus floats (#FF)
    else if (_v710Board && (port & 0x0007) == 0x0002)
    {
        result = 0xFF;
        for (IIoBusDevice* device : _ioDevices)
        {
            uint16_t offset = 0;
            if (device->Decodes(_ioBusAddress, offset))
            {
                result = device->Read(offset);
                _lastPortDecoded = true;
                break;
            }
        }
        disp.decodedPort = 0x00FA;
        disp.wasHandledInline = true;
    }

    // Port #FFFD - AY register read
    else if (IsPort_FFFD(port))
    {
        result = PeripheralPortIn(PORT_FFFD);
        _lastPortDecoded = true;
        disp.decodedPort = PORT_FFFD;
    }
    // Port #EFF7 - Extended control read
    else if (IsPort_EFF7(port))
    {
        result = _state->pEFF7;
        _lastPortDecoded = true;
        disp.decodedPort = 0xEFF7;
        disp.wasHandledInline = true;
    }
    // NOTE: the xxF7 window registers have no readback path - ZXMAK2
    // MemoryAtm710.cs, Xpeccy atm2PortMap and the original io.cpp in1()
    // all leave xxF7 reads unsubscribed (floating bus / 0xFF). This is
    // load bearing: the stock TR-DOS 5.04T $3D38 probe (OUT (F7),0 /
    // IN A,(F7), CP 1E/1F) must fail so that TR-DOS entry from the 128
    // menu boots classic TR-DOS instead of the sys-BIOS RST 08 launcher.

    // General Sound host ports (GS design §6): #B3/#BB decode by the low
    // byte with bit3 masked (the (port & 0xF7) == 0xB3 family in Unreal
    // io.cpp), mirrors normalized to the canonical device keys. #33 has no
    // read side - it stays undecoded here. PeripheralPortIn marks the port
    // decoded only when the card is fitted (GSType=Z80); without the card
    // the access keeps the floating-bus result
    else if ((port & 0x00F7) == 0x00B3)
    {
        const uint16_t gsPort = (port & 0x00FF) == 0x00BB ? 0x00BB : 0x00B3;
        result = PeripheralPortIn(gsPort);
        disp.decodedPort = gsPort;
    }
    // An external ZX-bus Kempston mouse card (IsPort_KempstonMouse)
    else if (uint8_t mouseRegister = 0; IsPort_KempstonMouse(port, mouseRegister))
    {
        result = _mouse->ReadRegister(mouseRegister);
        _lastPortDecoded = true;
        disp.decodedPort = mouseRegister == 0 ? 0xFADF : (mouseRegister == 1 ? 0xFBDF : 0xFFDF);
    }
    // Beta128 FDC ports: on the bus only while the shadow ports are (DOSEN || ~CPM, IsDosPortsEnabled), for
    // reads as for writes - ATM2 docs, UnrealSpeccy CF_DOSPORTS, ZXMAK2 DOSEN||SYSEN, Xpeccy/MAME/ZX-Evo RTL
    // agree. Outside it the port stays undecoded: the floating bus (or #FF), never the VG93's registers
    else if (IsBeta128Port(decodedPort) && IsDosPortsEnabled())
    {
        result = PeripheralPortIn(decodedPort);
        _lastPortDecoded = true;
        disp.decodedPort = decodedPort;
        AddFdcTurboWait(decodedPort);
    }

    // Port #FB read (A2..A0 = 011) that no card claimed (a ZX-Bus device answering its own port, as GS on #BB,
    // keeps the board off the bus): the printer status - D7 = BUSY' with its pull-up (R39), D0..D6 undriven:
    // #FF without a printer. The bus address latch cannot be read back (reference-atm2ioesp.md question 3)
    if (!_lastPortDecoded && _v710Board && (port & 0x0007) == 0x0003)
    {
        result = 0xFF;
        _lastPortDecoded = true;
        disp.decodedPort = 0x00FB;
        disp.wasHandledInline = true;
    }

    disp.wasDecoded = _lastPortDecoded;
    OnPortInComplete(port, result, pc, disp);
    return result;
}

/// The ATM Turbo 2 / 2+ boards have no mouse ("Kempston joystick and mouse - Not supported",
/// TURBO 2+ Assembly and Configuration Manual; the keyboard controller firmware has none). The
/// mouse ATM2 software uses (NedoOS) is an external Kempston mouse card on the ZX-bus, fitted with
/// [INPUT] Mouse=KEMPSTON. UnrealSpeccy's address rule (io.cpp): low byte #DF, A8 = 0 buttons
/// (#FADF), A8 = 1: A10 = 0 X (#FBDF), A10 = 1 Y (#FFDF); A8 = 0 with A10 = 1 is no register. A
/// card that decodes address lines only does not see the shadow ports, so neither does this
bool PortDecoder_ATM710::IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister) const
{
    if (!_mouse || !_mouse->IsPresent() || (port & 0x00FF) != 0x00DF)
        return false;
    if ((port & 0x0100) == 0)
    {
        if (port & 0x0400)
            return false;
        outRegister = 0;
        return true;
    }
    outRegister = (port & 0x0400) ? 2 : 1;
    return true;
}

void PortDecoder_ATM710::DecodePortOut(uint16_t port, uint8_t value, uint16_t pc)
{
    // The IDE board decodes first (UnrealSpeccy io.cpp order)
    if (TryIdePortOut(port, value, pc))
        return;

    PortDecodeDisposition disp;

    // decodePort() MUST run before the claim override below - see the comment
    // in DecodePortIn for why: IsBeta128Port() inside the override only
    // matches the canonical decoded port, not a dirty-high-byte raw one.
    uint16_t decodedPort = decodePort(port);

    // Full-decode low-byte claim override (see portdecoder.h): a registered
    // low-byte card (e.g. ZXM-MoonSound on #C4-#C7) owns this cycle, so the
    // motherboard's partial decode below must stand down. Without this, ATM's
    // A0-only #FE match and A15/A1-only #7FFD match steal the card's own
    // addr (#C4/#C6, A0=0) and data (#C5/#C7, A15=0) ports - writes leaked
    // into the border/beeper and paged RAM/ROM instead of reaching the card.
    // isRead=false: a write always stands the model decode down for a
    // registered low byte - there is no "drives the bus" ambiguity for an OUT.
    if (OverrideDecodeForFullDecodeClaim(port, decodedPort, disp, /*isRead*/ false))
    {
        OnPortOutComplete(port, value, pc, disp);
        return;
    }

    // Port trace attribution (if-chain decoder: no mask/match table). Each arm
    // names its port and device; a gated arm leaves wasDecoded clear
    disp.decodeRuleIndex = PortTraceRule::kNoTable;
    disp.wasDecoded = true;

    // Port #FB (A2..A0 = 011): the CT0..CT7 latch - the INTERNAL I/O bus address, the printer data and the
    // Covox DAC at once. It latches every such write, a card's or not (docs/inprogress/2026-10-02-atm2ioesp)
    if (_v710Board && (port & 0x0007) == 0x0003)
        _ioBusAddress = value;

    // A fitted SounDrive (behind the CPU-socket ZX-bus adapter) takes the writes to its addresses: the card changes
    // the base decode only while it is fitted, as on the 128K. The board's Beta 128 keeps #1F / #5F while the DOS
    // ports are open
    if (TrySoundriveOut(port, decodedPort, value, IsDosPortsEnabled()))
    {
        disp.decodedPort = (port & 0x00FF) == 0x00FB ? 0x00FB : port;
        disp.device = PortDeviceId::Covox;
        disp.wasHandledInline = true;
        OnPortOutComplete(port, value, pc, disp);
        return;
    }

    // Port #FA (A2..A0 = 010): IOWR' on the INTERNAL I/O connector
    if (_v710Board && (port & 0x0007) == 0x0002)
    {
        for (IIoBusDevice* device : _ioDevices)
        {
            uint16_t offset = 0;
            if (device->Decodes(_ioBusAddress, offset))
            {
                device->Write(offset, value);
                break;
            }
        }
        disp.decodedPort = 0x00FA;
        disp.wasHandledInline = true;
        OnPortOutComplete(port, value, pc, disp);
        return;
    }

    // Port #FE - border, beeper, tape
    if (IsPort_FE(port))
    {
        Default_Port_FE_Out(port, value, pc);
        disp.decodedPort = 0x00FE;
        disp.wasHandledInline = true;

        // ATM 4-bit border: A3 of the #FE port address is the bright bit.
        // It is re-latched by EVERY write (xpeccy atm2OutFE / evoOutFE:
        // nextbrd |= (port ^ 8) & 8) - not sticky - and extends the border
        // color to a 4-bit pointer into the #FF palette RAM.
        _state->atm.borderBright = (port & 0x0008) ? 0 : 1;
    }
    // Port #7FFD - 128K paging
    else if (IsPort_7FFD(port))
    {
        Port_7FFD_Out(port, value, pc);
        disp.decodedPort = 0x7FFD;
        disp.wasHandledInline = true;
    }
    // Port #FF77 - ATM control
    else if (IsPort_FF77(port))
    {
        disp.decodedPort = 0xFF77;
        disp.device = PortDeviceId::ATM_FF77;
        disp.wasHandledInline = true;
        disp.wasDecoded = IsDosPortsEnabled();
        // Hardware write gate = DOSEN || SYSEN (ZXMAK2 MemoryAtm710.cs
        // BusWritePortXX77_SYS; Xpeccy atm2PortMap gates the f7/77/ff
        // entries on the dos line; the original io.cpp wraps the whole
        // ATM710 xx77/xFF7 section in `if (comp.flags & CF_DOSPORTS)`).
        // CF_DOSPORTS is the active TR-DOS session; ~CPM (aFF77 bit 9
        // clear) keeps continuous access on outside sessions. PEN (bit 8)
        // is a mapping-only latch (set_banks `pen=0` -> all windows last
        // ROM page) and is NOT part of the port gate: with CPM set, code
        // executing from RAM closes the session (CF_LEAVEDOSRAM), so the
        // stock TR-DOS 5.04T $3D38 probe (LDIR'd to $5C92) cannot
        // reprogram the windows - its OUT (F7),0 is ignored, the IN
        // returns the floating bus and the probe fails, which boots
        // classic TR-DOS instead of the sys-BIOS launcher.
        if (IsDosPortsEnabled())
        {
            Port_FF77_Out(port, value, pc);
        }
        else
        {
            MLOGDEBUG("PortDecoder_ATM710: xx77 write to 0x%04X ignored (dos ports disabled)", port);
        }
    }
    // Port #FFF7 group - bank select
    else
    {
        // Port #EFF7 - extended control. Must be tested BEFORE the broad
        // #xFFF7 window decode: IsPort_FFF7 matches any low byte 0xF7, so
        // 0xEFF7 would otherwise land in the window-3 memory manager register
        // and never reach the system port (reference: Xpeccy pentevo.c
        // evoPortMap scans the exact-decoded EFF7 entry ahead of the x7F7
        // window entry)
        uint8_t windowIndex;
        if (IsPort_EFF7(port))
        {
            Port_EFF7_Out(port, value, pc);
            disp.decodedPort = 0xEFF7;
            disp.wasHandledInline = true;
        }
        else if (IsPort_FFF7(port, windowIndex))
        {
            disp.decodedPort = port;
            disp.device = PortDeviceId::Memory_Windows;
            disp.wasHandledInline = true;
            disp.wasDecoded = IsDosPortsEnabled();
            // Same DOSEN || SYSEN gate as xx77 above
            if (IsDosPortsEnabled())
            {
                Port_FFF7_Out(port, value, windowIndex, pc);
            }
            else
            {
                MLOGDEBUG("PortDecoder_ATM710: xFF7 write to 0x%04X ignored (dos ports disabled)", port);
            }
        }
        // Port #BFFD - AY data
        else if (IsPort_BFFD(port))
        {
            PeripheralPortOut(PORT_BFFD, value);
            disp.decodedPort = PORT_BFFD;
        }
        // Port #FFFD - AY register select
        else if (IsPort_FFFD(port))
        {
            PeripheralPortOut(PORT_FFFD, value);
            disp.decodedPort = PORT_FFFD;
        }
        // General Sound host ports (GS design §6): #B3/#BB decode by the low
        // byte with bit3 masked - the (port & 0xF7) == 0xB3 family in Unreal
        // io.cpp - and #33 fully. Explicit arms normalize mirrors to the
        // canonical device keys (the raw fall-through dispatches by the exact
        // 16-bit key and would miss e.g. OUT (#01B3),n). No collision with the
        // arms above: all three addresses carry A0=1 (outside #FE and both AY
        // decodes) and A1=1 (outside #7FFD), and their low bytes differ from
        // #77/#xF7 (memory-manager group) and the 0x9F palette mask. Placed
        // ahead of the Beta128 arm for the same reason as on the Pentagon
        // table: the GS addresses carry bits 7,1,0 that the #xxFF-family
        // system-register decodes key on
        else if ((port & 0x00F7) == 0x00B3)
        {
            const uint16_t gsPort = (port & 0x00FF) == 0x00BB ? 0x00BB : 0x00B3;
            PeripheralPortOut(gsPort, value);
            disp.decodedPort = gsPort;
        }
        else if ((port & 0x00FF) == 0x0033)
        {
            // GS control (bit7 reset, bit6 NMI) - write-only, no IN counterpart
            PeripheralPortOut(0x0033, value);
            disp.decodedPort = 0x0033;
        }
        else
        {
            // Beta128 FDC ports, gated as on reads (IsDosPortsEnabled; see DecodePortIn)
            if (IsBeta128Port(decodedPort) && IsDosPortsEnabled())
            {
                // The ATM-Turbo 2+ board does not wire #FF bit 6 to the VG93
                // DDEN input: double density (MFM) is permanent on this
                // machine. The monitor ROM itself writes #FF = 5C (bit 6 set,
                // which is FM on a genuine Beta128) right before its MFM
                // catalog reads, and both reference emulators agree - the
                // original Unreal wd93cmd.cpp latches only drive / side /
                // reset / HLT from the system register and ignores bit 6
                // entirely. Masking keeps the controller in MFM; the #FF
                // readback exposes only bits 0-5 plus DRQ/INTRQ, so the
                // change is invisible there.
                uint8_t fdcValue = value;
                if (decodedPort == 0x00FF)
                {
                    fdcValue &= 0b1011'1111;
                }
                PeripheralPortOut(decodedPort, fdcValue);
                disp.decodedPort = decodedPort;  // the FDC side of a shared #FF write is attributed
                AddFdcTurboWait(decodedPort);
            }

            // ATM palette RAM write. On the real bus the #xxFF access drives
            // BOTH the WD1793 system register and the palette DAC latch (xpeccy
            // atm2OutFF: "bdiOut already done"; pentevo evoOutFF forwards to
            // difOut() before the palette part), so the two are additive, not
            // exclusive - the decode sets overlap only on #FF itself
            if (IsPort_ATM_Palette(port) && IsPaletteWriteEnabled())
            {
                Port_ATM_Palette_Out(port, value);
                if (disp.decodedPort == 0x0000)
                {
                    disp.decodedPort = port;
                    disp.device = PortDeviceId::Palette;
                    disp.wasHandledInline = true;
                }
            }
        }
    }

    // The board's Covox DAC (builtin.covox, [SOUND] CovoxFB=1) sits on the CT latch: it hears every A2..A0 = 011
    // write that no arm above took (the GS's #B3 / #BB / #33 share the pattern), as the Covox device's #FB
    if (disp.decodedPort == 0x0000 && (port & 0x0007) == 0x0003 && _context->config.sound.covoxFB &&
        DispatchSelfDecodingOut(0x00FB, value))
    {
        disp.decodedPort = 0x00FB;
        disp.device = PortDeviceId::Covox;
        disp.wasHandledInline = true;
    }

    if (disp.decodedPort == 0x0000)
        disp.wasDecoded = false;  // no arm took it
    OnPortOutComplete(port, value, pc, disp);
}

void PortDecoder_ATM710::SetRAMPage(uint8_t page)
{
    if (_memory)
    {
        _memory->SetRAMPageToBank3(page);
    }
}

void PortDecoder_ATM710::SetROMPage(uint8_t page)
{
    if (_memory)
    {
        _memory->SetROMPage(page);
    }
}

/// endregion </Interface methods>

/// region <Port detection>

bool PortDecoder_ATM710::IsPort_FE(uint16_t port)
{
    // ATM 7.10: A2..A0 = 110 (the ATM 7.10 ports doc "#FE = %nnnnnnnn1111x110"; Xpeccy mask #07 = #06; MAME).
    // The open decode is on A2..A0: #FA = 010 and #FB = 011 are the INTERNAL I/O port pair, #FF = 111.
    // The boards that derive from this decoder without the v7.10 logic (ATM 4.50) keep A0 alone
    if (_v710Board)
        return (port & 0x0007) == 0x0006;
    return (port & 0x0001) == 0x0000;
}

bool PortDecoder_ATM710::IsPort_7FFD(uint16_t port)
{
    // Port #7FFD: A15=0, A1=0 (mask 0x8002). The write decoder D17 (555ID7) takes A9, A15 and /WR on its select
    // inputs and A1 on an enable; its Y1 output is the #7FFD strobe S128. The NedoPC fix ("the A9 line out of the #7FFD
    // select", diodes from D17.14 and D17.15) joins Y0 to Y1, so A9 drops out. A2 is not an input of D17 (green board
    // schematic CP7; UnrealSpeccy and ZXMAK2 decode 0x8002, Xpeccy 0x8202 for the board without the fix). A fitted
    // SounDrive takes its #F1 / #F9 first (TrySoundriveOut)
    static const uint16_t mask  = 0b1000'0000'0000'0010;
    static const uint16_t match = 0b0000'0000'0000'0000;
    return (port & mask) == match;
}

bool PortDecoder_ATM710::IsPort_FF77(uint16_t port)
{
    // ATM710: Full decode of low byte
    // Mask 0x00FF, match 0x0077
    return (port & 0x00FF) == 0x0077;
}

bool PortDecoder_ATM710::IsPort_FFF7(uint16_t port, uint8_t& windowIndex)
{
    // Port #xFFF7 group (memory manager registers): low byte = 0xF7
    // Window selected by A15:A14: 0x00F7 / 0x3FF7 = 0, 0x7FF7 = 1, 0xBFF7 = 2, 0xFFF7 = 3
    // Combined with 7FFD.4 to select one of 8 registers
    // (matches original Unreal Speccy io.cpp and ZXMAK2 MemoryAtm710.cs)

    if ((port & 0x00FF) != 0x00F7)  // Low byte = F7
        return false;

    windowIndex = (port >> 14) & 0x03;
    return true;
}

bool PortDecoder_ATM710::TrySoundriveOut(uint16_t port, uint16_t decodedPort, uint8_t value, bool fdcPortsOpen)
{
    // Without a card the claim bitmap test is the only cost
    return _selfDecodingClaims.IsClaimed(port) && !(fdcPortsOpen && IsBeta128Port(decodedPort)) &&
           DispatchSelfDecodingOut(port, value);
}

IdeAdapter::Gate PortDecoder_ATM710::IdeGate()
{
    IdeAdapter::Gate gate = PortDecoder::IdeGate();
    gate.dosPorts = IsDosPortsEnabled();
    return gate;
}

bool PortDecoder_ATM710::IsDosPortsEnabled()
{
    // DOSEN || SYSEN hardware gate (ZXMAK2 MemoryAtm710.cs, same shape as
    // PortDecoder_ATM3::IsManagerEnabled):
    // - CF_DOSPORTS = active TR-DOS session (the original io.cpp write
    //   gate `if (comp.flags & CF_DOSPORTS)`). Armed at cold boot by ~CPM
    //   (UpdateZ80Banks -> CF_TRDOS), for RM_DOS by SetROMMode, re-armed
    //   on every $3Dxx opcode fetch (Z80Step CF_SETDOSROM) and closed by
    //   execution from RAM (CF_LEAVEDOSRAM).
    // - ~CPM (aFF77 bit 9 clear) = SYSEN continuous access: the ports
    //   answer even outside a session (ZXMAK2's SYSEN forces DOSEN).
    // PEN (aFF77 bit 8) is deliberately NOT part of the gate - it only
    // disables the window mapping (all windows -> last ROM page).
    return ((_state->flags & CF_DOSPORTS) != 0) || ((_state->atm.aFF77 & ATM_AFF77_CPM) == 0);
}

bool PortDecoder_ATM710::IsPort_EFF7(uint16_t port)
{
    // Port #EFF7: Full decode
    return port == 0xEFF7;
}

bool PortDecoder_ATM710::IsPort_BFFD(uint16_t port)
{
    // Port #BFFD: A15=1, A14=0, A1=0
    static const uint16_t mask  = 0b1100'0000'0000'0010;
    static const uint16_t match = 0b1000'0000'0000'0000;
    return (port & mask) == match;
}

bool PortDecoder_ATM710::IsPort_FFFD(uint16_t port)
{
    // Port #FFFD: A15=1, A14=1, A1=0
    static const uint16_t mask  = 0b1100'0000'0000'0010;
    static const uint16_t match = 0b1100'0000'0000'0000;
    return (port & mask) == match;
}

bool PortDecoder_ATM710::IsBeta128Port(uint16_t decodedPort)
{
    return decodedPort == 0x001F || decodedPort == 0x003F ||
           decodedPort == 0x005F || decodedPort == 0x007F ||
           decodedPort == 0x00FF;
}

uint16_t PortDecoder_ATM710::decodePort(uint16_t port)
{
    // Basic port decoding for ATM710
    // Beta128 ports: mask low 7 bits, A7 is system register
    if ((port & 0x0001) == 0x0001 && (port & 0x00FF) <= 0x00FF)
    {
        if ((port & 0x001F) == 0x001F ||
            (port & 0x003F) == 0x003F ||
            (port & 0x005F) == 0x005F ||
            (port & 0x007F) == 0x007F)
        {
            return port & 0x00FF;
        }
    }
    return port;
}

bool PortDecoder_ATM710::IsPort_ATM_Palette(uint16_t port)
{
    // ATM710 palette write decode: mask 0x009F, value 0x00FF (xpeccy atm2PortMap
    // `{0x009f, 0x00ff, 1, ...}`) -> low byte must carry bits 0-4 and 7, giving
    // #xx9F / #xxBF / #xxDF / #xxFF. The service software writes #FF; the
    // wider group is the partially-decoded address the hardware actually matches
    return (port & 0x009F) == 0x009F;
}

bool PortDecoder_ATM710::IsPaletteWriteEnabled()
{
    // xpeccy gates the palette entry on the dos line (dos=1). unreal-ng's
    // equivalent for the ATM710 xx77/xFF7 group is DOSEN || SYSEN
    return IsDosPortsEnabled();
}

/// endregion </Port detection>

/// region <Port handlers>

void PortDecoder_ATM710::Port_7FFD_Out([[maybe_unused]] uint16_t port, uint8_t value, [[maybe_unused]] uint16_t pc)
{
    // If paging is locked, ignore writes (the lock is bit 5 of the accepted value)
    if (IsPagingLocked())
    {
        MLOGWARNING("Port_7FFD_Out: Paging locked, ignoring write of 0x%02X", value);
        return;
    }

    Apply7FFDWrite(port, value, pc);
}

void PortDecoder_ATM710::Apply7FFDWrite([[maybe_unused]] uint16_t port, uint8_t value, [[maybe_unused]] uint16_t pc)
{
    uint8_t oldValue = _state->p7FFD;
    _state->p7FFD = value;

    // Full set_banks() equivalent: window mapping + TR-DOS session flag re-derivation
    if (_memory)
        _memory->UpdateZ80Banks();

    // Update screen if shadow bit changed
    if ((oldValue ^ value) & PORT_7FFD_SCREEN)
    {
        if (_screen)
        {
            bool useShadowScreen = (value & PORT_7FFD_SCREEN) != 0;
            _screen->SetActiveScreen(useShadowScreen ? SpectrumScreenEnum::SCREEN_SHADOW : SpectrumScreenEnum::SCREEN_NORMAL);
        }
    }

    MLOGDEBUG("Port_7FFD_Out: value=0x%02X %s", value, Dump_7FFD_value(value).c_str());
}

void PortDecoder_ATM710::Port_FF77_Out(uint16_t port, uint8_t value, [[maybe_unused]] uint16_t pc)
{
    uint8_t oldValue = _state->pFF77;

    // Deliberately NO atm_memswap() on the pFF77 bit0 transition. The original
    // set_atm_FF77() does call it, but atm_memswap() opens with
    // `if (!conf.atm.mem_swap) return;` - the physical A5-A7<->A8-A10 RAM
    // permutation is gated behind the "AtmMemSwap" ini option and is OFF by
    // default, so bit0 is a plain video-mode bit. Running it unconditionally
    // scrambled all RAM on every video-mode change touching bit0 (2048.scl
    // mode 3 -> 0 at $E076 killed the machine one instruction after the OUT).

    // Store value and full port address
    _state->pFF77 = value;
    _state->atm.aFF77 = port;

    // Bit 6 = VE1: the keyboard controller off (all reads go to the ZX keyboard)
    if (_kbc)
        _kbc->SetVe1((value & 0x40) != 0);

    // Update video mode if changed (bits 0,1,2 per original Unreal Speccy)
    if ((oldValue ^ value) & ATM_FF77_VMODE_MASK)
    {
        uint8_t oldMode = oldValue & ATM_FF77_VMODE_MASK;
        uint8_t newMode = value & ATM_FF77_VMODE_MASK;
        MLOGINFO("Port_FF77_Out: Video mode changed from %d to %d (pFF77: 0x%02X -> 0x%02X)",
                 oldMode, newMode, oldValue, value);

        // Trigger video mode re-detection and framebuffer reallocation
        if (_context->pScreen)
        {
            _context->pScreen->InitRaster();
            MLOGINFO("Port_FF77_Out: InitRaster() called, new video mode: %d",
                     _context->pScreen->_vid.mode);
        }
        else
        {
            MLOGWARNING("Port_FF77_Out: pScreen is NULL, cannot trigger InitRaster()");
        }
    }

    // Update turbo mode
    updateTurboMode();

    // Full set_banks() equivalent: window mapping + TR-DOS session flag re-derivation
    if (_memory)
        _memory->UpdateZ80Banks();

    // Update INT gate (bit 5): controls whether external interrupts reach the CPU.
    // Original Unreal Speccy: cpu.int_gate = (comp.pFF77 & 0x20)
    // This is essential for proper boot sequence timing.
    if (_context && _context->pCore && _context->pCore->GetZ80())
    {
        _context->pCore->GetZ80()->int_gate = (value & ATM_FF77_INTGATE) != 0;
        MLOGDEBUG("Port_FF77_Out: int_gate=%d", _context->pCore->GetZ80()->int_gate ? 1 : 0);
    }

    MLOGDEBUG("Port_FF77_Out: port=0x%04X value=0x%02X %s", port, value, Dump_FF77_value(value).c_str());
}

void PortDecoder_ATM710::Port_FFF7_Out([[maybe_unused]] uint16_t port, uint8_t value, uint8_t windowIndex, [[maybe_unused]] uint16_t pc)
{
    // Determine which set of registers to use based on 7FFD.4
    uint8_t regSet = (_state->p7FFD & 0x10) ? 4 : 0;
    uint8_t regIndex = regSet + windowIndex;

    // The register contents come from the data bus alone: type in bits 6-7,
    // page in bits 0-5 (active-low). Expanded to the internal encoding:
    // [9:8] = type, [7:0] = page
    unsigned fullValue = (((value & 0xC0) << 2) | (value & 0x3F)) ^ 0x33F;
    _state->atm.pFFF7[regIndex] = fullValue;

    // Full set_banks() equivalent: window mapping + TR-DOS session flag re-derivation
    if (_memory)
        _memory->UpdateZ80Banks();

    MLOGDEBUG("Port_FFF7_Out: window=%d regIndex=%d value=0x%04X %s",
              windowIndex, regIndex, fullValue, Dump_FFF7_value(fullValue).c_str());
}

void PortDecoder_ATM710::Port_EFF7_Out([[maybe_unused]] uint16_t port, uint8_t value, [[maybe_unused]] uint16_t pc)
{
    _state->pEFF7 = value;

    // Re-evaluate the clock select. Inert on ATM 7.10 (its select reads pFF77
    // only), but updateTurboMode is virtual and ZX Evo baseconf / Pentevo does
    // take a clock bit from #EFF7 - PortDecoder_ATM3 overrides it (reference:
    // Xpeccy pentevo.c evoOutEFF7 recomputes on every latch write)
    updateTurboMode();

    MLOGDEBUG("Port_EFF7_Out: value=0x%02X %s", value, Dump_EFF7_value(value).c_str());
}

// Port of the xpeccy palette write (atm2.c atm2OutFF / pentevo.c evoOutFF -
// the two are byte-identical apart from the raw-register store). The ATM
// hardware samples the palette DAC inputs off BOTH buses: with the DD-palette
// option off (xpeccy default, flgDDP = 0) the inverted data value substitutes
// the port high byte, so a single OUT (#FF),A sets a 2-bits-per-channel color:
//   v = value ^ 0xFF                       (the DAC inputs are active-low)
//   blue  = v.0 << 3 | v.5 << 2 | v.0 << 1 | v.5      -> 0xA*v.0 + 5*v.5
//   red   = v.1 << 3 | v.6 << 2 | v.1 << 1 | v.6      -> 0xA*v.1 + 5*v.6
//   green = v.4 << 3 | v.7 << 2 | v.4 << 1 | v.7      -> 0xA*v.4 + 5*v.7
// Each 4-bit component expands x0x0x0x0-style through the {0x00, 0x11, ..
// 0xFF} ladder (atm2clev). The RAM cell is the 4-bit border color, and A14 of
// the last #xx77 write ("pen2") blocks the write entirely - the service ROM
// closes the palette that way (evoReset even starts with prt2 = 0x83).
void PortDecoder_ATM710::Port_ATM_Palette_Out(uint16_t port, uint8_t value)
{
    // pen2: A14 of the last #xx77 write disables palette writes
    if (_state->atm.aFF77 & ATM_AFF77_PEN2)
    {
        MLOGDEBUG("Port_ATM_Palette_Out: write to 0x%04X ignored (pen2 / A14 set)", port);
        return;
    }

    // Palette RAM cell pointer = the 4-bit border color
    const uint8_t cell = static_cast<uint8_t>((_state->border_attr & 0x07) | ((_state->atm.borderBright & 1) << 3));

    // Raw byte for the ATM3 #BE.0D readback (stored pre-inversion, xpeccy
    // `comp->regPal(adr) = val`)
    _state->atm.paletteRegs[cell] = value;

    const uint8_t v = static_cast<uint8_t>(value ^ 0xFF);  // inverse colors

    // The DAC's second bit of each channel: the inverted data value substituted for the port high byte (2 bits
    // per channel), or the real, inverted high byte when the board has the 4:4:4 palette on (ZX-Evo #BF bit 5)
    const uint16_t dacPort = PaletteLowBitsFromAddress()
                                 ? static_cast<uint16_t>((port & 0x00FF) | (~port & 0xFF00))
                                 : static_cast<uint16_t>((port & 0x00FF) | (static_cast<uint16_t>(v) << 8));

    // 4-bit DAC components, bit-for-bit as in atm2OutFF
    const uint8_t blue = static_cast<uint8_t>(((v & 0x01) << 3) | ((v & 0x20) >> 3) |
                                              ((dacPort & 0x0100) >> 7) | ((dacPort & 0x2000) >> 13));
    const uint8_t red = static_cast<uint8_t>(((v & 0x02) << 2) | ((v & 0x40) >> 4) |
                                             ((dacPort & 0x0200) >> 8) | ((dacPort & 0x4000) >> 14));
    const uint8_t green = static_cast<uint8_t>(((v & 0x10) >> 1) | ((v & 0x80) >> 5) |
                                               ((dacPort & 0x1000) >> 11) | ((dacPort & 0x8000) >> 15));

    // 4-bit -> 8-bit expansion ladder (atm2clev), ABGR packing like the ULA tables
    static constexpr uint8_t LEVELS[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                           0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    _state->atm.palette[cell] = 0xFF000000u | (static_cast<uint32_t>(LEVELS[blue]) << 16) |
                               (static_cast<uint32_t>(LEVELS[green]) << 8) | LEVELS[red];

    MLOGDEBUG("Port_ATM_Palette_Out: port=0x%04X value=0x%02X cell=%d -> 0x%08X",
              port, value, cell, _state->atm.palette[cell]);
    if (_context->pScreen)
        _context->pScreen->NoteVideoTableWrite(videomap::VideoTable::Palette, cell);  // the video change log
}

// Route a RAM page mapping to the bank-specific Memory API (helper for the
// ATM memory manager window loop below)
static void SetRAMPageToBank(Memory* memory, uint8_t bank, uint16_t page)
{
    switch (bank)
    {
        case 0:  memory->SetRAMPageToBank0(page); break;
        case 1:  memory->SetRAMPageToBank1(page); break;
        case 2:  memory->SetRAMPageToBank2(page); break;
        default: memory->SetRAMPageToBank3(page); break;
    }
}

void PortDecoder_ATM710::updateMemoryBanks()
{
    if (!_memory)
        return;

    // Faithful port of the original Unreal Speccy set_banks() MM_ATM710 / MM_ATM3
    // branch (memory.cpp). Masks mirror temp.ram_mask / temp.rom_mask.

    const CONFIG& config = _context->config;

    // RAM mask from the configured RAM size (ramsize is in KiB, pages are 16KiB)
    uint16_t ramPages = config.ramsize ? (config.ramsize / 16) : MAX_RAM_PAGES;
    uint8_t ramMask = static_cast<uint8_t>(ramPages - 1);

    // ROM mask from the actually loaded ROM banks
    uint8_t romBanks = (_context->pCore && _context->pCore->GetROM()) ? _context->pCore->GetROM()->GetROMBanksLoaded() : 0;
    uint8_t romMask = romBanks ? static_cast<uint8_t>(romBanks - 1) : 0;

    // ~CPM=0 (aFF77 bit 9 clear) selects the TR-DOS half of the ROM pair
    if (!(_state->atm.aFF77 & ATM_AFF77_CPM))
    {
        _state->flags |= CF_TRDOS;
    }
    bool trdos = (_state->flags & CF_TRDOS) != 0;

    // PEN=0 (aFF77 bit 8 clear): memory manager disabled - all four windows
    // read the last ROM page, writes go to the trash page
    if (!(_state->atm.aFF77 & ATM_AFF77_PEN))
    {
        _memory->SetROMPageToBank(0, romMask);
        _memory->SetROMPageToBank(1, romMask);
        _memory->SetROMPageToBank(2, romMask);
        _memory->SetROMPageToBank(3, romMask);
        return;
    }

    // Register set selected by 7FFD bit 4
    unsigned regSet = (_state->p7FFD & 0x10) ? 4 : 0;

    for (uint8_t bank = 0; bank < 4; bank++)
    {
        unsigned fff7 = _state->atm.pFFF7[regSet + bank];

        switch (fff7 & 0x300)
        {
            case 0x000:  // RAM from 7FFD
            {
                uint16_t page = (_state->p7FFD & 7) | (fff7 & 0xF8 & ramMask);
                SetRAMPageToBank(_memory, bank, page);
                break;
            }
            case 0x100:  // ROM from 7FFD (page LSB toggles the TR-DOS half)
            {
                uint16_t page = (fff7 & 0xFE & romMask) + (trdos ? 1 : 0);
                _memory->SetROMPageToBank(bank, page);
                break;
            }
            case 0x200:  // RAM from FFF7
            {
                uint16_t page = fff7 & 0xFF & ramMask;
                SetRAMPageToBank(_memory, bank, page);
                break;
            }
            case 0x300:  // ROM from FFF7
            default:
            {
                uint16_t page = fff7 & 0xFF & romMask;
                _memory->SetROMPageToBank(bank, page);
                break;
            }
        }
    }

    // PortDecoder_ATM3 overrides this for the BaseConf pager (NMI page, 1 MB
    // #7FFD bits, #EFF7 RAM 0)
}

void PortDecoder_ATM710::updateTurboMode()
{
    // ATM Turbo 2+ v7.10 clock select: pFF77 bit 3 alone, two states -
    // 7 MHz when set, 3.5 MHz when clear (reference: Xpeccy atm2.c atm2Out77,
    // `compSetHwTurbo(comp, (val & 0x08) ? 2 : 1)`; ZXMAK2 MemoryAtm710 draws
    // the same two-way normal/turbo distinction in atm710_z).
    //
    // The three-way 14 / 7 / 3.5 select that also reads pEFF7 bit 4 belongs to
    // ZX Evo baseconf / Pentevo (Xpeccy pentevo.c evoOut77d), a different
    // machine - ATM 7.10 has no 14 MHz mode and its #EFF7 carries no clock bit.
    //
    // Only hw_turbo_ratio is ours to write. next_z80_frequency_multiplier is
    // the HOST speed control, and Z80::ApplyQueuedFrequencyMultiplier composes
    //     current = next_z80_frequency_multiplier x hw_turbo_ratio
    // so writing both double-counts the clock (7 MHz became 4x, 14 MHz 16x)
    // and discards whatever speed the user selected. hw_turbo_ratio is also
    // what the audio path descales by (EmulatorState::AudioTstate), keeping the
    // AY at its fixed PSG clock while the CPU runs faster.
    //
    // The change is queued: Z80FrameCycle applies it at the next frame
    // boundary, and SoundManager::handleFrameStart re-clocks the synths.
    _state->hw_turbo_ratio = (_state->pFF77 & ATM_FF77_TURBO) ? 2 : 1;
    SyncTurboRamWaits();

    MLOGDEBUG("updateTurboMode: hw_turbo_ratio=%d (pFF77=0x%02X)", _state->hw_turbo_ratio, _state->pFF77);
}

void PortDecoder_ATM710::AddFdcTurboWait(uint16_t decodedPort)
{
    // v7.10 at 7 MHz: the WD1793 select (/VGCS: #1F, #3F, #5F, #7F - not the #FF system register) fires a short
    // WAIT through R1 / C9 (1 kOhm, 220 pF) into D98 / D73: one wait state. Gated by TURBO, none at 3.5 MHz
    // (reference-atm710-turbo-waits.md Q5; the assembly manual)
    if (!_v710Board || decodedPort == 0x00FF || _state->hw_turbo_ratio_applied != 2)
        return;
    Core* core = _context->pCore;
    if (core && core->IsContentionSwitchOn() && core->GetZ80())
        core->GetZ80()->AddWaitStates(1);
}

void PortDecoder_ATM710::AttachIoDevice(IIoBusDevice* device)
{
    if (device && std::find(_ioDevices.begin(), _ioDevices.end(), device) == _ioDevices.end())
        _ioDevices.push_back(device);
}

void PortDecoder_ATM710::DetachIoDevice(IIoBusDevice* device)
{
    _ioDevices.erase(std::remove(_ioDevices.begin(), _ioDevices.end(), device), _ioDevices.end());
}

void PortDecoder_ATM710::SyncTurboRamWaits()
{
    Core* core = _context->pCore;
    if (!_v710Board || !core || !core->GetZ80() || !_context->pMemory)
        return;
    // While the turbo bit is set; the overlay's waits follow the applied clock (the switch lands at the next frame)
    const bool wanted = (_state->pFF77 & ATM_FF77_TURBO) != 0;
    if (wanted == _turboRamWaitsInstalled)
        return;
    if (wanted)
    {
        if (!_turboRamOverlay)
            _turboRamOverlay = std::make_unique<Atm710TurboOverlay>(core, core->GetZ80(), _context->pMemory, _state);
        _turboRamWaitsInstalled = core->AddBusOverlay(_turboRamOverlay.get());
        if (!_turboRamWaitsInstalled)
            MLOGWARNING("PortDecoder_ATM710: no room for the turbo RAM wait overlay; turbo runs without waits");
    }
    else
    {
        core->RemoveBusOverlay(_turboRamOverlay.get());
        _turboRamWaitsInstalled = false;
    }
}

/// endregion </Port handlers>

/// region <Debug methods>

std::string PortDecoder_ATM710::Dump_7FFD_value(uint8_t value)
{
    std::string result;

    uint8_t ramPage = value & 0x07;
    bool shadowScreen = value & 0x08;
    bool romBank = value & 0x10;
    bool locked = value & 0x20;

    result = StringHelper::Format("RAM:%d SCR:%d ROM:%d LOCK:%d",
                                  ramPage, shadowScreen ? 1 : 0, romBank ? 1 : 0, locked ? 1 : 0);
    return result;
}

std::string PortDecoder_ATM710::Dump_FF77_value(uint8_t value)
{
    uint8_t videoMode = value & ATM_FF77_VMODE_MASK;

    const char* modeNames[] = { "EGA", "?", "HwMC", "ZX", "?", "?", "Text", "?" };

    return StringHelper::Format("VMODE:%d(%s) TURBO:%d INT:%d",
                                videoMode, modeNames[videoMode & 7],
                                (value & ATM_FF77_TURBO) ? 1 : 0,
                                (value & ATM_FF77_INTGATE) ? 1 : 0);
}

std::string PortDecoder_ATM710::Dump_FFF7_value(unsigned value)
{
    uint8_t memType = (value >> 8) & 0x03;
    uint8_t pageNum = value & 0xFF;

    const char* typeNames[] = { "RAM/7FFD", "ROM/7FFD", "RAM/FFF7", "ROM/FFF7" };

    return StringHelper::Format("TYPE:%s PAGE:%d", typeNames[memType], pageNum);
}

std::string PortDecoder_ATM710::Dump_EFF7_value(uint8_t value)
{
    return StringHelper::Format("TURBO3.5:%d LOCKMEM:%d ROCACHE:%d",
                                (value & ATM_EFF7_TURBO_3_5) ? 1 : 0,
                                (value & ATM_EFF7_LOCKMEM) ? 1 : 0,
                                (value & ATM_EFF7_ROCACHE) ? 1 : 0);
}

/// endregion </Debug methods>

std::vector<ttd::TTDDeviceType> PortDecoder_ATM710::GetTTDModelStateTypes() const
{
    std::vector<ttd::TTDDeviceType> ids = {ttd::TTDDeviceType::AtmPaging};
    if (GetKeyboardController())
        ids.push_back(ttd::TTDDeviceType::Atm2Kbc);   // the v7.xx keyboard controller, when fitted
    if (_v710Board)
        ids.push_back(ttd::TTDDeviceType::AtmIoBus);  // the INTERNAL I/O connector's #FB latch
    return ids;
}

std::vector<std::unique_ptr<ttd::TTDSerializable>> PortDecoder_ATM710::CreateTTDSerializers() const
{
    std::vector<std::unique_ptr<ttd::TTDSerializable>> serializers;
    serializers.push_back(std::make_unique<ttd::TTDAtmPaging>(_context));
    if (Atm2Kbc* kbc = GetKeyboardController())
        serializers.push_back(std::make_unique<ttd::TTDAtm2Kbc>(*kbc));
    if (_v710Board)
        serializers.push_back(std::make_unique<ttd::TTDAtmIoBus>(_context));
    return serializers;
}
