#include "stdafx.h"

#include "common/modulelogger.h"

#include "portdecoder_tsconf.h"
#include "emulator/platforms/tsconf/vdac4/esp/espapphost.h"
#include "emulator/platforms/tsconf/vdac4/esp/espxtensaruntime.h"
#include "emulator/platforms/tsconf/vdac4/vdac4board.h"
#include "emulator/platforms/tsconf/vdac4/vdac4espspi.h"
#include "emulator/slots/portowners.h"
#include "emulator/platforms/tsconf/tsconfprogramsnapshot.h"
#include "loaders/snapshot/snapshotcapture.h"

#include "emulator/io/mouse/mousemanager.h"

#include <algorithm>
#include <cstring>

#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/targets/gscardtarget.h"
#include "debugger/waits/pollmonitor.h"
#include "debugger/ttd/atm/ttdevoavrvolatile.h"
#include "debugger/ttd/atm/ttdevoflash.h"
#include "debugger/ttd/atm/ttdevomouse.h"
#include "debugger/ttd/atm/ttdevops2.h"
#include "debugger/ttd/atm/ttdevosdcard.h"
#include "debugger/ttd/tsconf/ttdtsconfstate.h"
#include "debugger/ttd/tsconf/ttdvdac2.h"
#include "debugger/ttd/tsconf/ttdvdac4.h"
#include "debugger/ttd/ttdds12887.h"
#include "emulator/media/mediaformatregistry.h"
#include "emulator/media/mediamanager.h"
#include "emulator/io/joystick/joystick.h"
#include "emulator/io/tape/tape.h"
#include "emulator/sound/covox.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/video/tsconf/screentsconf.h"
#include "emulator/cpu/core.h"
#include "emulator/emulator.h"
#include "emulator/memory/tsconf/tsconfmemory.h"
#include "emulator/platforms/tsconf/tsconfcraminit.h"
#include "emulator/platforms/tsconf/tsconfmemoryregions.h"
#include "emulator/platforms/tsconf/vdac2card.h"
#include "emulator/platforms/tsconf/vdac4/vdac4tang.h"
#include "emulator/video/screen.h"

/// region <Constructors / Destructors>

PortDecoder_TSConf::PortDecoder_TSConf(EmulatorContext* context) : PortDecoder(context)
{
    // A TS-Conf SDK program (an SPG) commits through the machine's own policy; its snapshot view exists while the window map is a Spectrum 128K
    SetSnapshotPolicy(&TsConfProgramSnapshot::Instance());
    SetSnapshotCapturePolicy(&snapshot::WindowMapCapture::Instance());

    BindRtc(_evoAvr);

    // border_change follows BORDER (the palette index the border is drawn with), whichever port wrote it
    _borderEventsByModel = true;

    // SD card: the Z-Controller registers and the DMA share the board's SPI
    // master ([V] top.v:1168-1189); a guest write is a TTD replay barrier (the
    // media manager's rule)
    _zc.SetDevice(&_sdCard);
    _dma.eventWatch = &_context->machineEventWatch;
    _dma.onFinish = [this]() {
        if (_dmaHistory.On() && !_context->ttdReplayActive)
        {
            const uint64_t frame = _context->emulatorState.frame_counter;
            _dmaHistory->UpdateLast([frame](TsDmaRecord& r) {
                if (!r.done)
                {
                    r.done = true;
                    r.endFrame = frame;
                }
            });
        }
    };
    _dma.onActivity = [this](bool started, uint8_t value) {
        GSReportHostEvent(_context, started ? GSCardEvent::TsDmaStart : GSCardEvent::TsDmaDone, value);
    };
    _dma.onAccess = [this](bool write, uint32_t byteAddress, uint8_t value) { ReportDmaAccess(write, byteAddress, value); };
    _engine.onBeam = [this](uint32_t from, uint32_t to) { WatchBeam(from, to); };
    _dma.SetSpi([this](bool read, uint8_t out) -> uint8_t {
        // The bus analyzer sees the DMA's bytes as the DMA's
        const bool tap = _spiTap.Active();
        if (tap) [[unlikely]]
            _spiTap.SetSource(BusSource::Dma);
        uint8_t result = 0xFF;
        if (read)
            result = _zc.ReadData();
        else
            _zc.WriteData(out);
        if (tap) [[unlikely]]
            _spiTap.SetSource(BusSource::Cpu);
        return result;
    });
    // Bus analyzer: one byte is 17 fclk at 28 MHz ([V] spi.v: the start clock + a 16-clock shift)
    _spiTap.SetDevice(0, "sd");
    _spiTap.SetByteTimeNs(17.0 * 1000.0 / 28.0);
    _spiTap.Attach(_context);
    _zc.SetTap(&_spiTap);
    _sdCard.SetBusTap(&_spiTap, 0);
    _sdCard.SetClock([this]() { return EmulatedMicroseconds(); });
    _sdCard.AttachHistory(_context, [context = _context]() { return slots::PortOwnerName(context, 0x0057, "sd-zc"); });
    // The VDAC2 card keeps time in raster tacts; it closes a frame once the
    // engine has accounted all of it (the DMA's last SPI bytes included)
    _engine.SetFrameEndListener([this]() {
        if (_vdac2)
        {
            _vdac2->OnFrameEnd();
            // The monitor follows msel as the last line latched it (the
            // card's CPLD switches the whole signal, vdac2-tdd.md §2.1);
            // switched per machine frame
            constexpr uint8_t kMsel = 0x04;
            _vdac2->SetShowing((_ts.latVConfig & kMsel) != 0);
        }
        if (_vdac4Board)
        {
            // The ESP's apps run on their own (DOOM draws without the Z80): bring it up to the frame's end
            _vdac4FrameEnd = true;
            _vdac4Board->OnFrameEnd();
            _vdac4FrameEnd = false;
        }
    });
    _sdCard.setWriteListener([this](uint64_t) {
        if (_context->pMediaManager)
            _context->pMediaManager->NoteWrite(_sdSlot.Descriptor().id);
    });
    if (_context->pMediaManager)
        _context->pMediaManager->RegisterSlot(_sdSlot);

    // Core creates TsConfMemory for this model; the windows are mapped from our state
    _tsMemory = dynamic_cast<TsConfMemory*>(_memory);
    if (_tsMemory)
    {
        _tsMemory->AttachState(&_ts);
        _tsMemory->AttachFlash(&_flash);
        _engine.AttachMemory(_tsMemory);
    }
    else
        MLOGWARNING("PortDecoder_TSConf: the memory subsystem is not TsConfMemory - windows stay at the reset layout");

    // The AVR is the board's PS/2 keyboard controller, as on ATM3: physical
    // host keys reach its scan code log (Wild Commander and NedoOS read only
    // that; the ZX matrix gets the translated keys as before)
    if (_context->pKeyboard)
        _context->pKeyboard->SetPs2Sink(&_evoAvr);

    // The AVR's PS/2 mouse is the board's mouse: the host mouse reaches it through the
    // emulator's mouse manager, and the Kempston-address ports read its registers
    _evoAvr.Ps2Mouse().SetFrameSource([context = _context] { return context->emulatorState.frame_counter; });
    _evoAvr.Ps2Mouse().SetConnected(_mouse && _mouse->IsPresent());
    if (_context->pMouseManager)
        _context->pMouseManager->AddSink(&_evoAvr.Ps2Mouse());

    // The AVR owns the board's resets: F12 released after a short hold = the
    // reset button, a key pressed with Ctrl+Alt held = the power cycle. The
    // sink is resolved when a reset fires: the decoder is built before
    // Emulator installs it
    _evoAvr.SetResetHandler([context = _context](bool hardReset) {
        if (!context->pSoftResetSink)
            return;
        if (hardReset)
            context->pSoftResetSink->RequestHardReset();
        else
            context->pSoftResetSink->RequestSoftReset();
    });
}

PortDecoder_TSConf::~PortDecoder_TSConf()
{
    _interrupts.SetLineSource(nullptr);
    _zc.AttachDevice(Vdac4EspSpi::kSpiSlot, nullptr, 0, false);
    _vdac4Board.reset();
    _zc.AttachDevice(Vdac2Card::kSpiSlot, nullptr, 0, false);
    _vdac4Tang = nullptr;
    _vdac2.reset();

    if (_context->pMediaManager)
        _context->pMediaManager->UnregisterSlot(_sdSlot.Descriptor().id);

    if (_context->pKeyboard && _context->pKeyboard->GetPs2Sink() == &_evoAvr)
        _context->pKeyboard->SetPs2Sink(nullptr);
    if (_context->pMouseManager)
        _context->pMouseManager->RemoveSink(&_evoAvr.Ps2Mouse());

    Core* core = _context->pCore;
    if (core)
    {
        core->RemoveBusOverlay(&_fmWindow);
        core->RemoveBusOverlay(&_dramWriteWait);
        core->RemoveBusOverlay(&_flash);
        Z80* z80 = core->GetZ80();
        if (z80 && z80->machineM1Hook == this)
            z80->machineM1Hook = nullptr;
        if (z80 && z80->GetInterruptSource() == &_interrupts)
            z80->SetInterruptSource(nullptr);
        if (z80 && z80->GetMachineStepHook() == &_engine)
            z80->SetMachineStepHook(nullptr);
    }

    // Core::Release deletes the memory before the decoder (and clears pMemory first): then there is nothing to detach
    if (_tsMemory && _context->pMemory == _tsMemory)
    {
        _tsMemory->AttachState(nullptr);
        _tsMemory->AttachFlash(nullptr);
    }
    _engine.AttachMemory(nullptr);

    // Battery-backed state outlives the machine ([EVO] NvramFile, shared with ATM3)
    const char* nvramPath = _context->config.atm.evo_nvram_path;
    if (_nvramLoaded && nvramPath[0] != '\0' && !_evoAvr.SaveNvram(nvramPath))
        MLOGWARNING("PortDecoder_TSConf: cannot save the ZX-Evo NVRAM to '%s'", nvramPath);
}

/// endregion </Constructors / Destructors>

/// region <Reset>

void PortDecoder_TSConf::PowerOn()
{
    // Registers the Z80 reset leaves alone start at 0 (FPGA configuration)
    std::memset(&_ts, 0, sizeof(_ts));
    std::memcpy(_ts.cram, kTsConfCramPowerOn, sizeof(_ts.cram));
    _ts.pwrUp = 1;
    _poweredOn = true;

    // The card is powered with the board
    if (_vdac2)
        _vdac2->PowerOn();
}

void PortDecoder_TSConf::ApplyTsBiosSdBootNvram()
{
    // TS-BIOS (28.04.2018) NVRAM cells #B0-#E7 as its Setup Utility saves them
    // after "Reset to" -> BD boot.$c on blank settings: every option at its
    // default, cell #B4 (Reset to) = 3, the CRC in #E6-#E7 valid. Captured from
    // the BIOS itself (tsconf_boot_test BOOT-3 steps, boot-and-storage-notes.md §1)
    static constexpr uint8_t kFirstCell = 0xB0;
    static constexpr uint8_t kCells[] = {
        0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x42, 0x08, 0x84, 0x10, 0xC6, 0x18, 0x08, 0x21,
        0x4A, 0x29, 0x8C, 0x31, 0xCE, 0x39, 0x21, 0x04, 0x63, 0x0C, 0xA5, 0x14, 0xE7, 0x1C, 0x29, 0x25,
        0x6B, 0x2D, 0xAD, 0x35, 0xEF, 0x3D, 0xA0, 0x75,
    };
    for (size_t i = 0; i < sizeof(kCells); ++i)
        _evoAvr.WriteRegister(static_cast<uint8_t>(kFirstCell + i), kCells[i]);
}

bool PortDecoder_TSConf::PeekEspAppByte(uint32_t address, uint8_t& value) const
{
#ifdef ENABLE_VDAC2
    return _vdac4Board != nullptr && _vdac4Board->Runtime().Host().PeekAppByte(address, value);
#else
    (void)address;
    (void)value;
    return false;
#endif
}

void PortDecoder_TSConf::RefreshVdac2Card()
{
#ifdef ENABLE_VDAC2
    // The firmware build is fixed per machine (the card is swapped with the
    // power off and the FPGA reflashed, vdac2-tdd.md §6.1); a test may change
    // the config and reset, so the card follows the config at every reset.
    // The VDAC4 board runs on the same VDAC2 build; its Tang takes the FT812's
    // place (docs/inprogress/2026-11-15-tsconf-vdac4/design.md §4, §5)
    const bool vdac2Build = VdacVersion() == 7;
    const bool wantVdac4 = vdac2Build && _context->config.ts_vdac4;
    const bool wantVdac2 = vdac2Build && !wantVdac4;
    const bool haveVdac4 = _vdac4Tang != nullptr;
    const bool haveVdac2 = _vdac2 != nullptr && !haveVdac4;
    if ((haveVdac2 && !wantVdac2) || (haveVdac4 && !wantVdac4))
    {
        _interrupts.SetLineSource(nullptr);
        _zc.AttachDevice(Vdac4EspSpi::kSpiSlot, nullptr, 0, false);
        _spiTap.SetDevice(Vdac4EspSpi::kSpiSlot, "");
        _vdac4Board.reset();
        _zc.AttachDevice(Vdac2Card::kSpiSlot, nullptr, 0, false);
        _spiTap.SetDevice(Vdac2Card::kSpiSlot, "");
        _vdac4Tang = nullptr;
        _vdac2.reset();
    }
    if ((wantVdac2 || wantVdac4) && !_vdac2)
    {
        // Time inside the frame: the engine's accounted position (the CPU's
        // tact at a port access, the DMA's while a transfer is accounted)
        auto raster = [this]() { return _ts.budgetRaster; };
        if (wantVdac4)
        {
            auto tang = std::make_unique<Vdac4Tang>(_context, raster);
            _vdac4Tang = tang.get();
            _vdac2 = std::move(tang);
            _spiTap.SetDevice(Vdac4Tang::kSpiSlot, "vdac4-ft");

            // The board's ESP32-S3 on slot 2 (#77 D4); its LINK reaches the Tang
            _vdac4BaseUs = 0;
            _vdac4Frames = _context->emulatorState.frame_counter;
            _vdac4Board = std::make_unique<Vdac4Board>(
                _context, *_vdac4Tang,
                [this]() {
                    // The board's own time base: the frames the CPU closed plus the CPU's position in its frame.
                    // Core counts a closed frame (frame_counter) where it rebases Z80::t; t_states + Z80::t is not
                    // monotonic: the main loop adds a frame to t_states at its frame end, while the CPU rolls over
                    // only once Z80::t reached the frame (a frame may close a few T-states early), and the engine's
                    // rollover catches its DMA up (SPI to this ESP included) after the rebase. A machine reset
                    // restarts frame_counter: the base keeps going
                    const EmulatorState& state = _context->emulatorState;
                    const uint64_t units = state.ttd_clock_units ? state.ttd_clock_units : 1;
                    const uint64_t span = static_cast<uint64_t>(_context->config.frame) * units;
                    const Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
                    const uint64_t inFrame = z80 ? std::min<uint64_t>(state.TtdTInFrame(z80->t), span) : 0;
                    if (state.frame_counter > _vdac4Frames)
                        _vdac4BaseUs += (state.frame_counter - _vdac4Frames) * _context->config.frame_duration_us;
                    _vdac4Frames = state.frame_counter;
                    const uint64_t us = _vdac4BaseUs + (span ? inFrame * _context->config.frame_duration_us / span : 0);
                    return us * 1000;
                },
                [this]() {
                    // Not from inside the engine: its DMA's SPI bytes reach the ESP while it advances
                    if (!_vdac4FrameEnd && !_engine.Advancing())
                        CatchUpEngine();
                });
            _zc.AttachDevice(Vdac4EspSpi::kSpiSlot, &_vdac4Board->Spi(), Vdac4EspSpi::kSpiSelectMask,
                             Vdac4EspSpi::kSpiSelectActiveHigh);
            _spiTap.SetDevice(Vdac4EspSpi::kSpiSlot, "vdac4-esp");
            _vdac4Board->PowerOn();
        }
        else
        {
            _vdac2 = std::make_unique<Vdac2Card>(_context, raster);
            _spiTap.SetDevice(Vdac2Card::kSpiSlot, "ft812");
        }
        static_assert(Vdac4Tang::kSpiSlot == Vdac2Card::kSpiSlot && Vdac4Tang::kSpiSelectMask == Vdac2Card::kSpiSelectMask,
                      "the VDAC4 FT812 core sits where the VDAC2 card's FT812 sits");
        _zc.AttachDevice(Vdac2Card::kSpiSlot, _vdac2.get(), Vdac2Card::kSpiSelectMask,
                         Vdac2Card::kSpiSelectActiveHigh);
        _interrupts.SetLineSource(&_vdac2Lines);
    }
#endif
}

bool PortDecoder_TSConf::Vdac2LineSource::DrivesLine(uint32_t line) const
{
    // msel = V_CONFIG bit 2 as latched at the line's start ([V] video_ports.v:
    // vconf <= vconf_r at line_start_s). A line that has not started yet will
    // latch the register as it is now: a V_CONFIG write brings the engine up
    // to the write first (IsVideoRegister), so no write can fall in between
    constexpr uint8_t kMsel = 0x04;
    const TsConfState& ts = _owner._ts;
    const uint8_t vConfig = line < ts.engNextLine ? _owner._engine.Line(line).vConfig : ts.regs[TsConfReg::VConfig];
    return (vConfig & kMsel) != 0;
}

size_t PortDecoder_TSConf::Vdac2LineSource::TakeLineEdges(uint32_t raster, uint32_t* out, size_t max)
{
    return _owner._vdac2 ? _owner._vdac2->TakeIntEdges(raster, out, max) : 0;
}

ITsConfLineSource::EdgeWatch PortDecoder_TSConf::Vdac2LineSource::Watch() const
{
    // The card is made before the source is set and dropped after it is cleared (RefreshVdac2Card): the fields live
    // as long as the controller looks at them. Vdac4Tang's TakeIntEdges gives nothing more than the card's (it only
    // holds INT_N inactive), so the card's quiet state is its quiet state too; while an ESP job may use the chip it
    // gives nothing at all and the chip is not read (hold)
    EdgeWatch w;
    if (_owner._vdac2)
        _owner._vdac2->IntEdgeWatch(w.hold, w.frameBase, w.nextEvent, w.edgeCount);
    return w;
}

/// Warm reset (hardware-spec §10). Not reset: BORDER, T_MAP_PAGE, T0/T1_G_PAGE,
/// SG_PAGE, the T0/T1 offsets, CRAM, SFILE, the cache contents (only
/// CACHE_CONFIG goes to 0; the entries live until the power is cut, [V]
/// zmem.v:231,267 no clear), the FM window address nibble
void PortDecoder_TSConf::reset()
{
    if (!_poweredOn)
        PowerOn();

    // The AVR keeps running through a Z80 reset, but the emulator's time base (t_states) starts again from 0: its
    // main-loop phase and EEPROM write are re-anchored there (EvoAvrWait counts in that time base)
    _evoAvr.Wait().Reset();
    // The flash chip has no reset pin; the time base restarts, so a running program / erase completes here
    _flash.OnMachineReset();

    // A mouse plugged in or out ([INPUT] Mouse=) re-runs the AVR's mouse reset; the
    // registers themselves outlive a Z80 reset (the AVR keeps running)
    _evoAvr.Ps2Mouse().SetConnected(_mouse && _mouse->IsPresent());

    uint8_t* r = _ts.regs;
    r[TsConfReg::VConfig] = 0x00;
    r[TsConfReg::VPage] = 0x05;
    r[TsConfReg::GXOffsL] = 0x00;
    r[TsConfReg::GXOffsH] = 0x00;
    r[TsConfReg::GYOffsL] = 0x00;
    r[TsConfReg::GYOffsH] = 0x00;
    r[TsConfReg::TConfig] = 0x00;
    r[TsConfReg::PalSel] = 0x0F;
    r[TsConfReg::Page0] = 0x00;
    r[TsConfReg::Page1] = 0x05;
    r[TsConfReg::Page2] = 0x02;
    r[TsConfReg::Page3] = 0x00;
    r[TsConfReg::FMaps] &= 0x0F;                // MEN cleared, address kept
    r[TsConfReg::SysConfig] = 0x00;
    r[TsConfReg::MemConfig] = TsConfMemConfig::Reset;
    r[TsConfReg::HsInt] = 0x01;
    r[TsConfReg::VsIntL] = 0x00;
    r[TsConfReg::VsIntH] = 0x00;
    r[TsConfReg::FddVirt] = 0x00;
    r[TsConfReg::IntMask] = 0x01;
    r[TsConfReg::CacheConfig] = 0x00;

    _interrupts.Reset();
    _ts.eff7 = 0;
    _ts.dos = 0;
    _ts.vdos = 0;
    _ts.preVdos = 0;
    _ts.lock48 = 0;
    _ts.opcodeLatch128 = 0;

    // Shared latches the generic surfaces show (debugger, snapshots)
    _state->p7FFD = 0x00;
    _state->pFE = 0xFF;
    _state->border_attr = 0x07;
    _state->hw_turbo_ratio = 1;
    _dma.Reset();
    _engine.Reset();

    // The battery-backed NVRAM comes from [EVO] NvramFile once, at power-on;
    // a Z80 reset does not touch the AVR
    if (!_nvramLoaded)
    {
        _nvramLoaded = true;
        const char* nvramPath = _context->config.atm.evo_nvram_path;
        const bool loaded = nvramPath[0] != '\0' && _evoAvr.LoadNvram(nvramPath);
        if (nvramPath[0] != '\0' && !loaded)
            MLOGINFO("PortDecoder_TSConf: no ZX-Evo NVRAM at '%s' yet, starting blank", nvramPath);
        // No saved settings: the TS-BIOS settings that boot from the SD card
        if (!loaded && _context->config.atm.ts_bios_sd_boot)
            ApplyTsBiosSdBootNvram();
    }

    if (_screen)
        _screen->SetBorderColor(COLOR_WHITE);

    // The VDAC2 card follows the configured build; it keeps running through
    // the Evo's reset (Vdac2Card::Reset)
    RefreshVdac2Card();
    if (_vdac2)
        _vdac2->Reset();

    // The card and its session writes survive a reset; the controller
    // deselects it ([V] zports.v: SPI chip selects reset to 1)
    _zc.Reset();

    ApplyState();
}

void PortDecoder_TSConf::ApplyState()
{
    _cramVersion++;  // a reset or a state load replaced CRAM
    if (_memory)
        _dma.Attach(_memory->RAMBase(), &GetIdeAdapter(), _memory);
    if (_context->pCore && _context->pCore->GetZ80())
        _dma.busWatch = &_context->pCore->GetZ80()->isDebugMode;
    // The VDAC builds are XTR_FEAT builds: they have DMA BLT2 (hardware-spec §0.1)
    _dma.SetBlt2Built(TsConfDma::kBuildHasBlt2 || _context->config.ts_vdac != 0);
    InstallInterrupts();
    _engine.RebuildLineTable();
    _engine.NoteStateApplied();
    UpdateBanks();
    RefreshM1Hook();
    RefreshFmWindow();
    ApplyClock();
    ApplyVideoPage();
}

/// endregion </Reset>

/// region <Port decode>

PortDecoder_TSConf::PortArm PortDecoder_TSConf::ClassifyPort(uint16_t port) const
{
    const uint8_t low = static_cast<uint8_t>(port);
    const bool fdcOpen = _ts.dos || (_ts.regs[TsConfReg::FddVirt] & 0x80);

    switch (low)
    {
        case 0xAF:
            return PortArm::TsRegister;
        case 0xFD:
            return (port & 0x8000) ? PortArm::Ay : PortArm::Paging7FFD;
        case 0xFE:
            return PortArm::KeyboardBorder;
        case 0xFB:
            return PortArm::Covox;
        case 0x1F:
            return fdcOpen ? PortArm::Fdc : PortArm::Joystick;
        case 0x3F:
        case 0x5F:
        case 0x7F:
        case 0xFF:
            return fdcOpen ? PortArm::Fdc : PortArm::ZxBus;
        case 0xF7:
            // Outside DOS the mainboard owns every #xxF7 ([V] zports.v:330 porthit && !dos; A8 = 0 reads #FF,
            // :474-475); in DOS the ZX-Bus, but the CMOS ports (A8 = 1) still reach the AVR inside vdos (:720-721)
            if (!_ts.dos || (_ts.vdos && (port & 0x0100)))
                return PortArm::Gluk;
            return PortArm::ZxBus;
        case 0xDF:
            return PortArm::Mouse;
        case 0x57:
            return PortArm::SdData;
        case 0x77:
            return PortArm::SdConfig;
        case 0xEF:
            return PortArm::ComPort;
        default:
            return PortArm::ZxBus;
    }
}

const char* PortDecoder_TSConf::RegisterName(uint8_t reg)
{
    switch (reg)
    {
        case 0x00: return "V_CONFIG";
        case 0x01: return "V_PAGE";
        case 0x02: return "G_X_OFFS_L";
        case 0x03: return "G_X_OFFS_H";
        case 0x04: return "G_Y_OFFS_L";
        case 0x05: return "G_Y_OFFS_H";
        case 0x06: return "T_CONFIG";
        case 0x07: return "PAL_SEL";
        case 0x0F: return "BORDER";
        case 0x10: return "PAGE0";
        case 0x11: return "PAGE1";
        case 0x12: return "PAGE2";
        case 0x13: return "PAGE3";
        case 0x15: return "FMAPS";
        case 0x16: return "T_MAP_PAGE";
        case 0x17: return "T0_G_PAGE";
        case 0x18: return "T1_G_PAGE";
        case 0x19: return "SG_PAGE";
        case 0x1A: return "DMAS_AL";
        case 0x1B: return "DMAS_AH";
        case 0x1C: return "DMAS_AX";
        case 0x1D: return "DMAD_AL";
        case 0x1E: return "DMAD_AH";
        case 0x1F: return "DMAD_AX";
        case 0x20: return "SYS_CONFIG";
        case 0x21: return "MEM_CONFIG";
        case 0x22: return "HS_INT";
        case 0x23: return "VS_INT_L";
        case 0x24: return "VS_INT_H";
        case 0x25: return "DMA_WPD";
        case 0x26: return "DMA_LEN";
        case 0x27: return "DMA_CTRL";
        case 0x28: return "DMA_NUM";
        case 0x29: return "FDD_VIRT";
        case 0x2A: return "INT_MASK";
        case 0x2B: return "CACHE_CONFIG";
        case 0x2D: return "DMA_WPA";
        case 0x40: return "T0_X_OFFS_L";
        case 0x41: return "T0_X_OFFS_H";
        case 0x42: return "T0_Y_OFFS_L";
        case 0x43: return "T0_Y_OFFS_H";
        case 0x44: return "T1_X_OFFS_L";
        case 0x45: return "T1_X_OFFS_H";
        case 0x46: return "T1_Y_OFFS_L";
        case 0x47: return "T1_Y_OFFS_H";
        default: return "";
    }
}

std::vector<PortTraceCodeName> PortDecoder_TSConf::GetPortTraceCodeTable() const
{
    std::vector<PortTraceCodeName> table = {
        {static_cast<uint16_t>(PortArm::ZxBus), "ZxBus"},
        {static_cast<uint16_t>(PortArm::TsRegister), "TsRegister"},
        {static_cast<uint16_t>(PortArm::Paging7FFD), "Paging7FFD"},
        {static_cast<uint16_t>(PortArm::Ay), "Ay"},
        {static_cast<uint16_t>(PortArm::KeyboardBorder), "KeyboardBorder"},
        {static_cast<uint16_t>(PortArm::Covox), "SoundDac"},
        {static_cast<uint16_t>(PortArm::Fdc), "Fdc"},
        {static_cast<uint16_t>(PortArm::Joystick), "Joystick"},
        {static_cast<uint16_t>(PortArm::Gluk), "Gluk"},
        {static_cast<uint16_t>(PortArm::Mouse), "Mouse"},
        {static_cast<uint16_t>(PortArm::SdData), "SdData"},
        {static_cast<uint16_t>(PortArm::SdConfig), "SdConfig"},
        {static_cast<uint16_t>(PortArm::ComPort), "ComPort"},
    };
    for (uint32_t reg = 0; reg < 0x100; reg++)
    {
        const char* name = RegisterName(static_cast<uint8_t>(reg));
        if (name[0])
            table.push_back({static_cast<uint16_t>(kTraceRegisterBase + reg), name});
    }
    return table;
}

PortDecodeDisposition PortDecoder_TSConf::TraceDisposition(PortArm arm, uint16_t port)
{
    PortDecodeDisposition disp;
    disp.decodeRuleIndex = PortTraceRule::kNoTable;
    // The internal code: the register for #xxAF, else the decode arm
    disp.internalCode = arm == PortArm::TsRegister ? static_cast<uint16_t>(kTraceRegisterBase + (port >> 8))
                                                   : static_cast<uint16_t>(arm);
    switch (arm)
    {
        case PortArm::TsRegister:
        case PortArm::Gluk:
        case PortArm::Mouse:
            disp.decodedPort = port;
            disp.wasHandledInline = true;
            break;
        case PortArm::Paging7FFD:
            disp.decodedPort = 0x7FFD;
            disp.wasHandledInline = true;
            break;
        case PortArm::Ay:
            disp.decodedPort = (port & 0x4000) ? 0xFFFD : 0xBFFD;
            break;
        case PortArm::KeyboardBorder:
            disp.decodedPort = 0x00FE;
            disp.wasHandledInline = true;
            break;
        case PortArm::Fdc:
            disp.decodedPort = static_cast<uint16_t>(port & 0x00FF);
            break;
        case PortArm::Covox:
        case PortArm::Joystick:
        case PortArm::SdData:
        case PortArm::SdConfig:
        case PortArm::ComPort:
            disp.decodedPort = static_cast<uint16_t>(port & 0x00FF);
            disp.wasHandledInline = true;
            break;
        case PortArm::ZxBus:
        default:
            break;
    }
    return disp;
}

uint8_t PortDecoder_TSConf::DecodePortIn(uint16_t port, uint16_t pc)
{
    // The Nemo IDE decodes first (technical-design §3.11)
    if (uint8_t ideValue = 0xFF; TryIdePortIn(port, pc, ideValue))
    {
        ApplyIdeStall();
        return ideValue;
    }

    uint8_t result = 0xFF;
    const PortArm arm = ClassifyPort(port);
    ApplyExternalIoStall(port, arm);

    // A registered ZX-Bus card that fully decodes this low byte owns the cycle
    // (see portdecoder.h); the FDC arm passes its canonical low byte for the
    // Beta-128 session arbitration
    PortDecodeDisposition claim;
    uint16_t decodedPort = (arm == PortArm::Fdc) ? static_cast<uint16_t>(port & 0x00FF) : port;
    if (arm != PortArm::TsRegister && OverrideDecodeForFullDecodeClaim(port, decodedPort, claim, /*isRead*/ true))
    {
        result = GetCachedFullDecodeInValue(port);
        _lastPortDecoded = true;
        OnPortInComplete(port, result, pc, claim);
        return result;
    }

    _lastPortDecoded = true;
    switch (arm)
    {
        case PortArm::TsRegister:
            result = ReadRegister(static_cast<uint8_t>(port >> 8));
            // The wait accounting: a status register polled (DMA_STATUS #27AF bit 7, STATUS #00AF)
            if (_context->pPollMonitor) [[unlikely]]
                ReportPollRead(*_context, PollSource::TsConfRegister, port >> 8, result, pc);
            break;
        case PortArm::KeyboardBorder:
            result = Default_Port_FE_In(port, pc);
            break;
        case PortArm::Ay:
            // #FFFD reads the selected AY register; #BFFD is write-only
            result = (port & 0x4000) ? PeripheralPortIn(PORT_FFFD) : 0xFF;
            break;
        case PortArm::Fdc:
            result = FdcAccess(static_cast<uint8_t>(port), /*isWrite*/ false, 0);
            break;
        case PortArm::Joystick:
            // Kempston joystick outside DOS (as ATM3). No device or not fitted: 0x00
            result = Default_Port_KempstonJoystick_In();
            break;
        case PortArm::Gluk:
            result = DecodeF7In(port);
            break;
        case PortArm::Mouse:
        {
            // #xxDF: A8 = 0 buttons + wheel, A8 = 1: A10 ? Y : X ([V] zkbdmus.v:107)
            const uint8_t reg = (port & 0x0100) ? ((port & 0x0400) ? 2 : 1) : 0;
            result = _evoAvr.Ps2Mouse().ReadRegister(reg);  // the AVR's PS/2 mouse registers; #FF with no mouse
            break;
        }
        case PortArm::SdConfig:
            // Constant "card present, writable" ([V] zports.v:460-465); the
            // real detect / write-protect switches are in AVR register C
            result = 0x00;
            break;
        case PortArm::SdData:
            CatchUpEngine();  // a running SPI DMA owns the master up to now
            if (_spiTap.Checking()) [[unlikely]]
                CheckSpiDmaCollision(false, 0xFF);
            result = _zc.ReadData();
            break;
        case PortArm::ComPort:
        case PortArm::Paging7FFD:
            // COM port (not emulated) reads #FF; #7FFD is write-only
            result = 0xFF;
            break;
        case PortArm::Covox:
        case PortArm::ZxBus:
        default:
            _lastPortDecoded = false;
            // General Sound host ports: #B3/#BB by the low byte with bit 3 masked
            if ((port & 0x00F7) == 0x00B3)
            {
                const uint16_t gsPort = (port & 0x00FF) == 0x00BB ? 0x00BB : 0x00B3;
                result = PeripheralPortIn(gsPort);
            }
            break;
    }

    PortDecodeDisposition trace = TraceDisposition(arm, port);
    trace.wasDecoded = _lastPortDecoded;
    OnPortInComplete(port, result, pc, trace);
    return result;
}

void PortDecoder_TSConf::DecodePortOut(uint16_t port, uint8_t value, uint16_t pc)
{
    if (TryIdePortOut(port, value, pc))
    {
        ApplyIdeStall();
        return;
    }

    const PortArm arm = ClassifyPort(port);
    ApplyExternalIoStall(port, arm);

    PortDecodeDisposition claim;
    uint16_t decodedPort = (arm == PortArm::Fdc) ? static_cast<uint16_t>(port & 0x00FF) : port;
    if (arm != PortArm::TsRegister && OverrideDecodeForFullDecodeClaim(port, decodedPort, claim, /*isRead*/ false))
    {
        OnPortOutComplete(port, value, pc, claim);
        return;
    }

    switch (arm)
    {
        case PortArm::TsRegister:
            WriteRegister(static_cast<uint8_t>(port >> 8), value);
            break;
        case PortArm::Paging7FFD:
            Write7FFD(value);
            break;
        case PortArm::Ay:
            PeripheralPortOut((port & 0x4000) ? PORT_FFFD : PORT_BFFD, value);
            break;
        case PortArm::KeyboardBorder:
        {
            FlushVideo();
            PortFeOut(port, value, pc);
            // BORDER = {PAL_SEL[3:0], 0, D[2:0]} with the PAL_SEL latched at the line start (§3.4; [V]
            // video_ports.v:109 takes `palsel`, :160): FlushVideo brought the line engine up to this write
            const uint8_t before = _ts.regs[TsConfReg::Border];
            _ts.regs[TsConfReg::Border] = static_cast<uint8_t>(((_ts.latPalSel & 0x0F) << 4) | (value & 0x07));
            NoteBorderRegister(before);
            break;
        }
        case PortArm::Covox:
            DacWrite(value);  // any #xxFB, never gated ([V] zports.v:490)
            break;
        case PortArm::Fdc:
            FdcAccess(static_cast<uint8_t>(port), /*isWrite*/ true, value);
            break;
        case PortArm::Gluk:
            DecodeF7Out(port, value);
            break;
        case PortArm::SdData:
            CatchUpEngine();
            if (_spiTap.Checking()) [[unlikely]]
                CheckSpiDmaCollision(true, value);
            _zc.WriteData(value);
            break;
        case PortArm::SdConfig:
            // [1] SD /CS; [2] FT812, [3] SD2, [4] ESP chip selects are not fitted
            CatchUpEngine();
            if (_spiTap.Checking()) [[unlikely]]
                CheckSpiDmaCollision(true, value);
            _zc.WriteConfig(value);
            break;
        case PortArm::Joystick:
        case PortArm::Mouse:
        case PortArm::ComPort:
            // No write side; swallowed, never reaches the ZX-Bus
            break;
        case PortArm::ZxBus:
        default:
            // General Sound host ports: #B3/#BB (bit 3 masked) and #33 (NeoGS)
            if ((port & 0x00F7) == 0x00B3)
                PeripheralPortOut((port & 0x00FF) == 0x00BB ? 0x00BB : 0x00B3, value);
            else if ((port & 0x00FF) == 0x0033)
                PeripheralPortOut(0x0033, value);
            break;
    }

    PortDecodeDisposition trace = TraceDisposition(arm, port);
    trace.wasDecoded = trace.decodedPort != 0x0000;
    OnPortOutComplete(port, value, pc, trace);
}

/// endregion </Port decode>

/// region <Registers>

uint8_t PortDecoder_TSConf::ReadRegister(uint8_t reg)
{
    switch (reg)
    {
        case TsConfReg::VConfig:
        {
            // STATUS: [6] PWR_UP (cleared by the read), [2:0] VDAC_VER (§3.3)
            const uint8_t status = static_cast<uint8_t>((_ts.pwrUp ? 0x40 : 0x00) | VdacVersion());
            _ts.pwrUp = 0;
            return status;
        }
        case TsConfReg::Page2:
        case TsConfReg::Page3:
            return _ts.regs[reg];
        case TsConfReg::DmaCtrl:
            // DMA_STATUS: [7] busy, as of this cycle
            CatchUpEngine();
            return _dma.Busy() ? 0x80 : 0x00;
        default:
            return 0xFF;
    }
}

std::string PortDecoder_TSConf::RegistersDevice() const
{
    return slots::PortOwnerName(_context, 0x00AF, "ts-registers");
}

/// The register write, after the board latched it; a DMA_CTRL write is a launch too (after it: the counters it took)
void PortDecoder_TSConf::RecordRegister(uint8_t reg, uint8_t value)
{
    const Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    const uint64_t frame = _context->emulatorState.frame_counter;
    const uint16_t tacts = z80 ? static_cast<uint16_t>(z80->t) : 0;
    const uint16_t pc = z80 ? z80->m1_pc : 0;
    if (_registerHistory.On())
        _registerHistory->Push({ .frame = frame, .tacts = tacts, .pc = pc, .reg = reg, .value = value });
    if (reg != TsConfReg::DmaCtrl || !_dmaHistory.On())
        return;
    TsDmaRecord record;
    record.frame = frame;
    record.tacts = tacts;
    record.pc = pc;
    record.device = static_cast<uint8_t>(((value >> 4) & 0x08) | (value & 0x07));
    record.flags = _ts.dmaFlags;
    record.source = _ts.dmaSrc << 1;
    record.destination = _ts.dmaDst << 1;
    record.burst = static_cast<uint16_t>(_ts.regs[TsConfReg::DmaLen] + 1);
    record.blocks = static_cast<uint16_t>(_ts.regs[TsConfReg::DmaNum] + 1);
    record.aborted = _dmaRunningAtWrite;
    _dmaHistory->Push(record);
}

void PortDecoder_TSConf::WriteRegister(uint8_t reg, uint8_t value)
{
    if (reg >= TsConfReg::kCount)
        return;  // not a built register

    if (IsVideoRegister(reg))
        FlushVideo();
    else if (reg >= TsConfReg::DmaSAl && reg <= TsConfReg::DmaNum)
    {
        CatchUpEngine();  // the DMA runs up to the write
        // The bus analyzer: a DMA register written while an SPI DMA still runs (#1A..#1F, #26..#28; not the
        // registers between them)
        const bool dmaRegister = reg <= TsConfReg::DmaDAx || reg >= TsConfReg::DmaLen;
        if (dmaRegister && _spiTap.Checking() && _dma.SpiBusy()) [[unlikely]]
            _spiTap.DmaRegisterWhileBusy(reg, value);
    }
    else if (reg == TsConfReg::IntMask || reg == TsConfReg::HsInt || reg == TsConfReg::VsIntL || reg == TsConfReg::VsIntH)
    {
        // The interrupt events up to the write happened under the old mask / position (the controller evaluates
        // them lazily): a line end at tact 0 must not latch because the mask is set later in that tact
        if (_context->pCore && _context->pCore->GetZ80())
            _interrupts.CatchUpTo(_context->pCore->GetZ80()->t);
    }
    const uint8_t previous = _ts.regs[reg];
    _ts.regs[reg] = value;

    switch (reg)
    {
        case TsConfReg::Border:
            NoteBorderRegister(previous);
            break;
        case TsConfReg::GYOffsL:
        case TsConfReg::GYOffsH:
            _ts.yOffsPending = 1;  // the row counter reloads at the next line start (§4.2)
            break;
        case TsConfReg::VConfig:
            // Latched at the next line start; the screen's mode label follows
            if (_context->pScreen)
                _context->pScreen->InitRaster();
            break;
        case TsConfReg::VPage:
            ApplyVideoPage();
            break;
        case TsConfReg::Page0:
        case TsConfReg::Page1:
        case TsConfReg::Page2:
        case TsConfReg::Page3:
            UpdateBanks();
            break;
        case TsConfReg::FMaps:
            RefreshFmWindow();
            break;
        case TsConfReg::SysConfig:
            // Bit 2 is copied into all four CACHE_CONFIG bits (§2.5); the clock switches now (§11)
            _ts.regs[TsConfReg::CacheConfig] = (value & 0x04) ? 0x0F : 0x00;
            ApplyClock();
            break;
        case TsConfReg::MemConfig:
            UpdateBanks();
            RefreshM1Hook();
            break;
        case TsConfReg::FddVirt:
            UpdateBanks();  // CF_DOSPORTS follows VG_OPEN
            break;
        case TsConfReg::CacheConfig:
            break;  // read live by every CPU RAM read (TsConfMemory::CacheRead)
        case TsConfReg::IntMask:
            _interrupts.OnMaskWrite(value);
            break;
        case TsConfReg::DmaSAl:
        case TsConfReg::DmaSAh:
        case TsConfReg::DmaSAx:
        case TsConfReg::DmaDAl:
        case TsConfReg::DmaDAh:
        case TsConfReg::DmaDAx:
            _dma.WriteAddress(reg, value);
            break;
        case TsConfReg::DmaCtrl:
            _dmaRunningAtWrite = _dma.Busy();
            _dma.Launch(value);
            break;
        default:
            break;
    }
    if ((_registerHistory.On() || _dmaHistory.On()) && !_context->ttdReplayActive) [[unlikely]]
        RecordRegister(reg, value);
}

void PortDecoder_TSConf::NoteBorderRegister(uint8_t before)
{
    const uint8_t after = _ts.regs[TsConfReg::Border];
    if (_context->machineEventWatch && after != before) [[unlikely]]
        GSReportHostEvent(_context, GSCardEvent::BorderChange, after, before);
}

void PortDecoder_TSConf::EnterSpectrum128Paging([[maybe_unused]] uint16_t pc)
{
    // Mapped mode (W0NoMap = 0), ROM128 as #7FFD bit 4 now has it (the snapshot's own #7FFD write follows), 128K decode
    const uint8_t rom128 = static_cast<uint8_t>((_state->p7FFD >> 4) & 0x01);
    WriteRegister(TsConfReg::MemConfig,
                  static_cast<uint8_t>((static_cast<uint8_t>(TsConfLck128::Mode128K) << 6) | rom128));
    RefreshM1Hook();   // the DOS trap is armed in mapped mode with ROM128 = 1
}

void PortDecoder_TSConf::ApplyBootROMDefaults(ROMModeEnum mode)
{
    if (mode != RM_DOS)
        return;

    // Window 0 in mapped mode is the ROM group {service, TR-DOS, 128, 48} of PAGE0 (here 0: TS-BIOS, TR-DOS 5.04T,
    // 128, 48) picked by ~DOS and ROM128. Memory::SetROMMode(RM_DOS) right after this sets #7FFD bit 4 to match
    _state->p7FFD |= 0x10;
    _ts.regs[TsConfReg::Page0] = 0x00;
    _ts.regs[TsConfReg::MemConfig] =
        static_cast<uint8_t>((static_cast<uint8_t>(TsConfLck128::Mode128K) << 6) | TsConfMemConfig::Rom128);
    _ts.dos = 1;
    UpdateBanks();
    RefreshM1Hook();
}

uint16_t PortDecoder_TSConf::GetClockSelect() const
{
    return static_cast<uint16_t>(_ts.regs[TsConfReg::SysConfig] & 0x03);
}

void PortDecoder_TSConf::RestoreClockSelect(uint16_t select)
{
    const uint8_t sysConfig = _ts.regs[TsConfReg::SysConfig];
    const uint8_t value = static_cast<uint8_t>((sysConfig & ~0x03) | (select & 0x03));
    if (value != sysConfig)
        WriteRegister(TsConfReg::SysConfig, value);
}

/// #7FFD (hardware-spec §2.3): ROM128 = D4, V_PAGE = D3 ? 7 : 5 immediately,
/// PAGE3 per LCK128, lock48 = D5 outside 1024K mode; ignored while locked
void PortDecoder_TSConf::Write7FFD(uint8_t value)
{
    if (_ts.lock48)
        return;

    FlushVideo();
    _state->p7FFD = value;

    uint8_t& memConfig = _ts.regs[TsConfReg::MemConfig];
    memConfig = static_cast<uint8_t>((memConfig & ~TsConfMemConfig::Rom128) | ((value >> 4) & 0x01));
    _ts.regs[TsConfReg::VPage] = (value & 0x08) ? 0x07 : 0x05;

    const uint8_t low3 = value & 0x07;
    const uint8_t d7d6 = static_cast<uint8_t>((value & 0xC0) >> 3);  // D7:D6 -> bits 4:3
    TsConfLck128 mode = _ts.Lck128();
    if (mode == TsConfLck128::Auto)
        mode = _ts.opcodeLatch128 ? TsConfLck128::Mode128K : TsConfLck128::Mode512K;

    switch (mode)
    {
        case TsConfLck128::Mode512K:
            _ts.regs[TsConfReg::Page3] = static_cast<uint8_t>(d7d6 | low3);
            break;
        case TsConfLck128::Mode128K:
            _ts.regs[TsConfReg::Page3] = low3;
            break;
        case TsConfLck128::Mode1024K:
        default:
            _ts.regs[TsConfReg::Page3] = static_cast<uint8_t>((value & 0x20) | d7d6 | low3);
            break;
    }

    if (_ts.Lck128() != TsConfLck128::Mode1024K)
        _ts.lock48 = (value & 0x20) ? 1 : 0;

    // V_PAGE bypasses the line latch ([V] video_ports.v:150-151)
    _engine.SetLiveVideoPage(_ts.regs[TsConfReg::VPage]);

    ApplyVideoPage();
    UpdateBanks();
    RefreshM1Hook();
}

/// endregion </Registers>

/// region <Beta-128 and the virtual TR-DOS (hardware-spec §8.2)>

/// One cycle on #1F/#3F/#5F/#7F (VG93) or #FF (system register), reached while
/// DOS || VG_OPEN ([V] zports.v:638-651):
/// - the VG93 is selected only outside vdos and when the latched drive is not
///   virtual (FDD_VIRT bit); the drive select bits of a #FF write latch always;
/// - vdos starts at the next M1 after any such access in DOS to a virtual
///   drive, and ends at once on a VG93 register access (not #FF) inside vdos.
/// The virtual drive is Z80 code in RAM page #FF (placed by the BIOS); the
/// emulator only swaps it in
uint8_t PortDecoder_TSConf::FdcAccess(uint8_t port, bool isWrite, uint8_t value)
{
    const bool systemPort = port == 0xFF;
    const bool virtualDrive = (_ts.regs[TsConfReg::FddVirt] >> (_ts.vgDrive & 0x03)) & 1;
    const bool chipSelected = !_ts.vdos && !virtualDrive;

    uint8_t result = 0xFF;  // an unselected VG93 leaves the bus floating
    if (chipSelected)
    {
        if (isWrite)
            PeripheralPortOut(port, value);
        else
            result = PeripheralPortIn(port);
    }
    if (systemPort && !isWrite)
    {
        // VGSYS: {INTRQ, DRQ, 111111}, driven while DOS || VG_OPEN whatever the chip select ([V] zports.v:330,
        // 344-347,447-448) - also for a virtual drive and inside vdos
        result = static_cast<uint8_t>((chipSelected ? result : PeripheralPortIn(port)) | 0x3F);
    }
    if (isWrite && systemPort)
        _ts.vgDrive = value & 0x03;

    Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (_ts.dos && !_ts.vdos && virtualDrive)
    {
        // The interrupt controller's vdos is pre_vdos: it holds INT from this access on ([V] top.v:1106)
        if (!_ts.preVdos && z80)
            _interrupts.OnVdosEnter(z80->t);
        _ts.preVdos = 1;
        RefreshM1Hook();
    }
    else if (_ts.vdos && !systemPort)
    {
        _ts.vdos = 0;
        if (z80)
            _interrupts.OnVdosExit(z80->t);
        DosStall();
        UpdateBanks();
        RefreshM1Hook();
    }
    return result;
}

/// endregion </Beta-128>

/// region <Gluk CMOS and #EFF7 (hardware-spec §9)>

/// Reachable when (EFF7[7] || DOS) && (!DOS || vdos): not from the TR-DOS ROM,
/// yes inside vdos ([V] zports.v:719-732)
bool PortDecoder_TSConf::CmosReachable() const
{
    return ((_ts.eff7 & 0x80) || _ts.dos) && (!_ts.dos || _ts.vdos);
}

uint8_t PortDecoder_TSConf::DecodeF7In(uint16_t port)
{
    // Only the data port (#BFF7, A14 = 0) answers. Inside vdos the AVR gets the read (portf7_rd allows vdos,
    // [V] zports.v:721) but the FPGA does not drive the bus: porthit takes #xxF7 only while !dos (:330), and vdos
    // is always in DOS - the CPU reads #FF
    if ((port & 0x0100) && (port & 0x4000) == 0 && CmosReachable())  // portf7_rd needs A8 = 1 (zports.v:721)
    {
        // wait_start_gluclock = gluclock_on && !a[14] && (portf7_rd || portf7_wr) ([V] zports.v:763): the Z80
        // waits on /WAIT until the AVR answers (zwait.v:39-43), inside vdos too
        ConfigureAvrWait();
        _evoAvr.HoldForGlukAccess(_context, true, 0xFF);
        const uint8_t value = _evoAvr.ReadData();
        return _ts.dos ? 0xFF : value;
    }
    return 0xFF;
}

void PortDecoder_TSConf::DecodeF7Out(uint16_t port, uint8_t value)
{
    if (!(port & 0x0100))
        return;  // portf7_wr needs A8 = 1 ([V] zports.v:720): the mainboard takes A8 = 0 and does nothing

    // Gating as latched before this cycle
    const bool cmos = CmosReachable();

    // #EFF7 (A12 = 0): writable only outside DOS, only bit 7 is used
    if ((port & 0x1000) == 0 && !_ts.dos)
        _ts.eff7 = value;

    if (cmos && (port & 0x2000) == 0)
        _evoAvr.WriteAddress(value);
    if (cmos && (port & 0x4000) == 0)
    {
        // The data write waits for the AVR like a read ([V] zports.v:763); an OUT with A13 = A14 = 0 hands it the
        // new address too (wait_addr and wait_write latch the same din, :743-749)
        ConfigureAvrWait();
        _evoAvr.HoldForGlukAccess(_context, false, value);
        _evoAvr.WriteData(value);
    }
}

Uart16550::AvrFirmware PortDecoder_TSConf::ConfigureAvrWait()
{
    // The TS-Conf FPGA needs a TS-Labs AVR firmware: 2016-02 or the current line (2016-04 on), the default. The
    // current one serves the wait ports with zx_wait_task (since 2021-04-28: cells #F0-#FF in the status byte), the
    // 2016-02 one with the BaseConf-style path (SPI #41 for the cell)
    const auto configured = static_cast<Uart16550::AvrFirmware>(_context ? _context->config.atm.evo_avr : 0);
    const Uart16550::AvrFirmware firmware = configured == Uart16550::AvrFirmware::Ts2016Feb
                                                ? Uart16550::AvrFirmware::Ts2016Feb
                                                : Uart16550::AvrFirmware::Ts2016Apr;
    const Uart16550::Params p = Uart16550::EvoAvrParams(firmware);
    _evoAvr.SetWaitFirmware(firmware == Uart16550::AvrFirmware::Ts2016Feb ? EvoAvr::WaitHandler::TsOld
                                                                          : EvoAvr::WaitHandler::TsShort,
                            EvoAvrWait::Timing{p.avrClockHz, p.isrCycles, p.loopCycles, p.waitChecksPerLoop});
    return firmware;
}

PortDecoder::RtcBinding PortDecoder_TSConf::GetRtcBinding()
{
    RtcBinding binding;
    binding.chip = &_evoAvr;
    binding.ports = "#DFF7 address, #BFF7 data (after #EFF7 bit 7, never from the TR-DOS ROM)";
    binding.nvramFile = _context->config.atm.evo_nvram_path;
    return binding;
}

/// endregion </Gluk CMOS>

/// region <Derived machinery>

void PortDecoder_TSConf::UpdateBanks()
{
    if (_memory)
        _memory->UpdateZ80Banks();
}

void PortDecoder_TSConf::BeforeRelease()
{
    _flash.SaveIfUnsaved();
    if (_vdac2)
        _vdac2->BeforeRelease();
}

void PortDecoder_TSConf::OnFrameEnd()
{
    _flash.OnFrameEnd();
}

/// The M1 hook runs only while it has work: the auto-LCK128 opcode latch, an
/// armed DOS trap (mapped mode and ROM128 = 1), an open DOS session or the
/// 14 MHz DRAM waits (an M1 miss waits longer than a data read)
void PortDecoder_TSConf::RefreshM1Hook()
{
    Core* core = _context->pCore;
    if (!core || !core->GetZ80())
        return;

    const uint8_t memConfig = _ts.MemConfig();
    const bool trapArmed = !(memConfig & TsConfMemConfig::W0NoMap) && (memConfig & TsConfMemConfig::Rom128);
    const bool waits14 = (_ts.regs[TsConfReg::SysConfig] & 0x02) != 0;
    const bool needed = _ts.Lck128() == TsConfLck128::Auto || trapArmed || _ts.dos || _ts.preVdos || waits14;

    Z80* z80 = core->GetZ80();
    if (needed)
        z80->machineM1Hook = this;
    else if (z80->machineM1Hook == this)
        z80->machineM1Hook = nullptr;
}

/// DOS switching before the opcode read ([V] zmem.v:80,87-88), so the fetch
/// at #3Dxx already sees TR-DOS:
///   on:  fetch at #3D00-#3DFF, mapped mode, ROM128 = 1
///   off: fetch at >= #4000, not while vdos
void PortDecoder_TSConf::BeforeMachineM1(uint16_t address)
{
    if (_tsMemory && (_ts.regs[TsConfReg::SysConfig] & 0x02))
        _tsMemory->NoteM1Fetch();

    // A trapped FDC access enters vdos at the next M1 ([V] zmem.v pre_vdos)
    if (_ts.preVdos)
    {
        _ts.preVdos = 0;
        _ts.vdos = 1;
        UpdateBanks();
    }

    if (!_ts.dos)
    {
        const uint8_t memConfig = _ts.MemConfig();
        if ((address & 0xFF00) == 0x3D00 && !(memConfig & TsConfMemConfig::W0NoMap) &&
            (memConfig & TsConfMemConfig::Rom128))
        {
            _ts.dos = 1;
            DosStall();
            UpdateBanks();
            RefreshM1Hook();
        }
    }
    else if (address >= 0x4000 && !_ts.vdos)
    {
        _ts.dos = 0;
        UpdateBanks();
        RefreshM1Hook();
    }
}

/// Another idle fetch at `address` changes nothing: no 14 MHz wait, no vdos to enter, no DOS switch at it (the auto
/// LCK128 latch takes the same byte again)
bool PortDecoder_TSConf::RepeatM1IsInert(uint16_t address) const
{
    if ((_ts.regs[TsConfReg::SysConfig] & 0x02) || _ts.preVdos)
        return false;
    if (_ts.dos)
        return address < 0x4000 || _ts.vdos;
    const uint8_t memConfig = _ts.MemConfig();
    return (address & 0xFF00) != 0x3D00 || (memConfig & TsConfMemConfig::W0NoMap) || !(memConfig & TsConfMemConfig::Rom128);
}

/// Auto LCK128: every M1 latches !(D7 ^ D6) of the fetched byte (§2.3)
void PortDecoder_TSConf::OnMachineM1(uint16_t address)
{
    if (_ts.Lck128() != TsConfLck128::Auto || !_memory)
        return;

    const uint8_t opcode = _memory->DirectReadFromZ80Memory(address);
    _ts.opcodeLatch128 = (((opcode >> 7) ^ (opcode >> 6)) & 1) ? 0 : 1;
}

bool PortDecoder_TSConf::IsVideoRegister(uint8_t reg)
{
    return reg <= TsConfReg::PalSel || reg == TsConfReg::Border ||
           (reg >= TsConfReg::TMapPage && reg <= TsConfReg::SGPage) ||
           (reg >= TsConfReg::T0XOffsL && reg <= TsConfReg::T1YOffsH);
}

void PortDecoder_TSConf::CheckSpiDmaCollision(bool write, uint8_t value)
{
    if (_dma.SpiBusy())
        _spiTap.DmaCollision(write, value);
}

void PortDecoder_TSConf::CatchUpEngine()
{
    Core* core = _context->pCore;
    if (core && core->GetZ80())
        _engine.CatchUp(core->GetZ80()->t);
}

void PortDecoder_TSConf::FlushVideo()
{
    Core* core = _context->pCore;
    if (!core || !core->GetZ80())
        return;
    _engine.CatchUp(core->GetZ80()->t);
    if (_context->pScreen)
        _context->pScreen->UpdateScreen();
}

/// The interrupt controller owns /INT; the engine advances with the CPU and
/// drives it (§3.8)
void PortDecoder_TSConf::InstallInterrupts()
{
    Core* core = _context->pCore;
    if (!core || !core->GetZ80())
        return;

    Z80* z80 = core->GetZ80();
    if (z80->GetInterruptSource() != &_interrupts)
        z80->SetInterruptSource(&_interrupts);
    if (z80->GetMachineStepHook() != &_engine)
        z80->SetMachineStepHook(&_engine);

    // A DMA CRAM write draws the picture up to its moment first (TIM-5)
    _engine.SetVideoFlush([this](uint32_t raster) {
        if (auto* screen = dynamic_cast<ScreenTSConf*>(_context->pScreen))
            screen->DrawTo(raster);
    });
    _engine.SetVideoCatchUp([this]() { VideoCatchUpToStepEnd(); });
}

void PortDecoder_TSConf::RefreshFmWindow()
{
    Core* core = _context->pCore;
    if (!core)
        return;

    if (_ts.FmEnabled())
    {
        // Only 0x000-0x4FF of the 4 KB window has an effect (§2.4)
        _fmWindow.windowStart = _ts.FmBase();
        _fmWindow.windowEnd = static_cast<uint32_t>(_ts.FmBase()) + 0x500;
        core->AddBusOverlay(&_fmWindow);
    }
    else
    {
        core->RemoveBusOverlay(&_fmWindow);
    }
}

void PortDecoder_TSConf::FmWindow::onWrite(uint16_t addr, uint8_t value, [[maybe_unused]] bool romPaged)
{
    TsConfState& ts = _owner._ts;
    const uint16_t offset = static_cast<uint16_t>(addr - ts.FmBase());

    if (offset < 0x400)
    {
        // CRAM (0x000-0x1FF) / SFILE (0x200-0x3FF): the even byte is stashed,
        // the odd one commits {D, stash} to entry A[8:1]
        if ((offset & 1) == 0)
        {
            ts.fmStash = value;
            return;
        }
        const uint8_t index = static_cast<uint8_t>(offset >> 1);
        _owner.CommitTableWord(offset < 0x200, index, static_cast<uint16_t>((value << 8) | ts.fmStash));
    }
    else
    {
        // 0x400-0x4FF: +0x400+n is OUT (n << 8 | #AF): a port breakpoint on that port sees it
        EmulatorContext* context = _owner._context;
        if (context->pDebugManager && context->pEmulator && context->pCore->GetZ80()->isDebugMode) [[unlikely]]
        {
            const uint16_t port = static_cast<uint16_t>((offset & 0xFF) << 8 | 0xAF);
            const uint16_t id = context->pDebugManager->GetBreakpointsManager()->HandlePortOut(port, value);
            if (id != BRK_INVALID)
                context->pEmulator->OnBreakpointHit(id, port, BreakpointHitKind::PortOut);
        }
        _owner.WriteRegister(static_cast<uint8_t>(offset), value);
    }
}

void PortDecoder_TSConf::ReportDmaAccess(bool write, uint32_t byteAddress, uint8_t value)
{
    // The CPU's rule: 'breakpoints' off (a typed BASIC line, a step over's run) is off for the DMA too
    if (!_context->pDebugManager || !_context->pEmulator || !_context->pMemory->BreakpointsActive())
        return;
    BreakpointManager& brk = *_context->pDebugManager->GetBreakpointsManager();
    const uint8_t page = static_cast<uint8_t>(byteAddress >> 14);
    const uint16_t offset = static_cast<uint16_t>(byteAddress & 0x3FFF);
    const uint16_t id = write ? brk.HandlePageWrite(BANK_RAM, page, offset, value) : brk.HandlePageRead(BANK_RAM, page, offset, value);
    if (id != BRK_INVALID) [[unlikely]]
        _context->pEmulator->OnBreakpointHit(id, offset, write ? BreakpointHitKind::DmaWrite : BreakpointHitKind::DmaRead);
}

/// A beam breakpoint's place on TS-Conf: line 0..319 of the raster, hc the CPU tact in the line (0..223, 3.5 MHz)
void PortDecoder_TSConf::WatchBeam(uint32_t from, uint32_t to)
{
    if (!_context->pDebugManager || !_context->pEmulator)
        return;
    const uint16_t id = _context->pDebugManager->GetBreakpointsManager()->HandleBeam([&](uint16_t line, uint16_t hc) {
        if (line >= TsConfEngine::kLines || hc >= TsConfEngine::kLineTacts)
            return false;
        const uint32_t at = static_cast<uint32_t>(line) * TsConfEngine::kLineTacts + hc;
        return at >= from && at < to;
    });
    if (id != BRK_INVALID)
        _context->pEmulator->OnBreakpointHit(id, 0, BreakpointHitKind::Beam);
}

void PortDecoder_TSConf::CommitTableWord(bool cram, uint8_t index, uint16_t word)
{
    FlushVideo();  // CRAM is read per dot; SFILE per line (TSU)
    if (cram)
    {
        _ts.cram[index] = word;
        _cramVersion++;
        if (_context->pScreen)  // the video change log (DMA CRAM writes count in /state/tsconf dma)
            _context->pScreen->NoteVideoTableWrite(videomap::VideoTable::Palette, index);
    }
    else
        _ts.sfile[index] = word;
}

void PortDecoder_TSConf::CollectMemoryRegions(std::vector<IDeviceMemoryRegion*>& out)
{
    if (!_cramRegion)
    {
        _cramRegion = std::make_unique<TsConfTableRegion>(*this, true);
        _sfileRegion = std::make_unique<TsConfTableRegion>(*this, false);
    }
    out.push_back(_cramRegion.get());
    out.push_back(_sfileRegion.get());
}

void PortDecoder_TSConf::DramWriteWait::onBeforeWrite([[maybe_unused]] uint16_t addr)
{
    _owner.VideoCatchUpToStepEnd();
}

void PortDecoder_TSConf::VideoCatchUpToStepEnd()
{
    // The screen is created with the machine and replaced with it: looked up again only when the pointer changed
    Screen* screen = _context->pScreen;
    if (screen != _catchUpScreenBase) [[unlikely]]
    {
        _catchUpScreenBase = screen;
        _catchUpScreen = dynamic_cast<ScreenTSConf*>(screen);
    }
    if (_catchUpScreen)
        _catchUpScreen->CatchUpToStepEnd();
}

void PortDecoder_TSConf::DramWriteWait::onWrite(uint16_t addr, [[maybe_unused]] uint8_t value,
                                                [[maybe_unused]] bool romPaged)
{
    if (_owner._tsMemory)
        _owner._tsMemory->AfterWrite(addr);
}

/// SYS_CONFIG[1:0]: 3.5, 7, 14, 14 MHz, switched right after the OUT (§11).
/// Only hw_turbo_ratio is written: the host speed control composes on top
void PortDecoder_TSConf::ApplyClock()
{
    static constexpr uint8_t kRatio[4] = {1, 2, 4, 4};
    const uint8_t ratio = kRatio[_ts.regs[TsConfReg::SysConfig] & 0x03];
    Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    // 14 MHz: DRAM reads wait for the arbiter (TIM-1); the M1 hook tells the
    // memory which read is the opcode fetch
    const bool waits14 = ratio == 4 && z80;
    if (_tsMemory)
        _tsMemory->SetDramWaits(waits14 ? z80 : nullptr, &_arbiter);
    _arbiter.Reset();
    if (Core* core = _context->pCore)
        core->AddBusOverlay(&_dramWriteWait);  // every CPU write: the DRAM budget, at 14 MHz also its wait
    RefreshM1Hook();
    if (_state->hw_turbo_ratio == ratio)
        return;

    _state->hw_turbo_ratio = ratio;
    if (z80)
    {
        // A running frame pulse keeps the clocks it has counted across the switch (TsConfInterrupts)
        uint32_t elapsed = 0;
        const bool pulse = _interrupts.BeforeClockSwitch(z80->t, elapsed);
        z80->ApplyHardwareTurboNow();
        if (pulse)
            _interrupts.AfterClockSwitch(z80->t, elapsed);
    }
}

/// V_PAGE on the ZX screen until the TS video engine (phase 3): pages 5 and 7
/// are the two 128K screens
void PortDecoder_TSConf::ApplyVideoPage()
{
    if (_screen)
        _screen->SetActiveScreen(_ts.regs[TsConfReg::VPage] == 0x07 ? SCREEN_SHADOW : SCREEN_NORMAL);
}

/// endregion </Derived machinery>

/// region <TTD>

PortDecoder::NetworkCapabilities PortDecoder_TSConf::DescribeNetwork()
{
    NetworkCapabilities caps;
    caps.serialPort = NetworkCapabilities::SerialPort::ZiFi;
    const Uart16550::AvrFirmware firmware = ConfigureAvrWait();
    caps.uart = Uart16550::EvoAvrParams(firmware);
    caps.avrWait = &_evoAvr.Wait();   // #xxEF and #BFF7 share the AVR's main loop (zwait.v)
    caps.firmware = Uart16550::AvrFirmwareName(firmware);
    caps.zifi = true;
    // The FPGA packs the high byte into 5 bits (slavespi.v: ~&a[7:6] ? 10h : {&a[7:4], a[3:0]}), the AVR
    // expands them: #00..#BF and #F0..#F7 the data register, #C0..#EF the registers #C0..#CF (#D0..#EF
    // are aliases), #F8..#FF the 16550 (reference-zifi.md §2.2)
    caps.serialRegister = [](uint16_t port) {
        const uint8_t high = static_cast<uint8_t>(port >> 8);
        if (high < 0xC0 || (high >= 0xF0 && high < 0xF8))
            return ComPortRegister::kDataRegion;
        if (high >= 0xF8)
            return static_cast<int>(high - 0xF8);
        return ComPortRegister::kZiFiBase + (high & 0x0F);
    };
    caps.waitPortInterrupt = [this]() { _interrupts.RaiseWaitPort(); };
    return caps;
}

std::vector<ttd::TTDDeviceType> PortDecoder_TSConf::GetTTDModelStateTypes() const
{
    std::vector<ttd::TTDDeviceType> ids = {ttd::TTDDeviceType::TsConfPaging, ttd::TTDDeviceType::EvoSdCard,
                                          ttd::TTDDeviceType::Ds12887, ttd::TTDDeviceType::EvoPs2,
                                          ttd::TTDDeviceType::EvoMouse, ttd::TTDDeviceType::EvoAvrVolatile,
                                          ttd::TTDDeviceType::EvoFlash};
    // The VDAC2 card's FT812 (also the VDAC4 Tang's): its memory first, then the card and chip state (restore
    // order = id order). The VDAC4 board adds the Tang, the ESP, its app host and the Tang's Quake II core (ttdvdac4.h)
    if (_vdac2 && _vdac2->IsReady())
    {
        ids.push_back(ttd::TTDDeviceType::Vdac2Memory);
        ids.push_back(ttd::TTDDeviceType::Vdac2);
    }
    if (_vdac4Tang && _vdac4Board)
    {
        ids.push_back(ttd::TTDDeviceType::Vdac4Tang);
        ids.push_back(ttd::TTDDeviceType::Vdac4Esp);
        ids.push_back(ttd::TTDDeviceType::Vdac4EspCpu);
        ids.push_back(ttd::TTDDeviceType::Vdac4Q2);
    }
    return ids;
}

std::vector<std::unique_ptr<ttd::TTDSerializable>> PortDecoder_TSConf::CreateTTDSerializers() const
{
    auto* self = const_cast<PortDecoder_TSConf*>(this);
    std::vector<std::unique_ptr<ttd::TTDSerializable>> serializers;
    serializers.push_back(std::make_unique<ttd::TTDTsConfState>(*self));
    serializers.push_back(std::make_unique<ttd::TTDEvoSdCard>(self->_sdCard, self->_zc));
    serializers.push_back(std::make_unique<ttd::TTDDs12887>(self->_evoAvr));
    serializers.push_back(std::make_unique<ttd::TTDEvoPs2>(self->_evoAvr));
    serializers.push_back(std::make_unique<ttd::TTDEvoMouse>(self->_evoAvr.Ps2Mouse()));
    serializers.push_back(std::make_unique<ttd::TTDEvoAvrVolatile>(self->_evoAvr));
    serializers.push_back(std::make_unique<ttd::TTDEvoFlash>(self->_flash));
    if (self->_vdac2 && self->_vdac2->IsReady())
    {
        serializers.push_back(std::make_unique<ttd::TTDVdac2Memory>(*self->_vdac2));
        serializers.push_back(std::make_unique<ttd::TTDVdac2>(*self->_vdac2));
    }
    if (self->_vdac4Tang && self->_vdac4Board)
    {
        serializers.push_back(std::make_unique<ttd::TTDVdac4Tang>(*self->_vdac4Tang));
        serializers.push_back(
            std::make_unique<ttd::TTDVdac4Esp>(*self->_vdac4Board, self->_vdac4BaseUs, self->_vdac4Frames));
        auto espCpu = std::make_unique<ttd::TTDVdac4EspCpu>(*self->_vdac4Board);
        // The Quake II core goes with the ESP's keyframes (the same list owns both)
        auto q2 = std::make_unique<ttd::TTDVdac4Q2>(*self->_vdac4Tang, *espCpu);
        serializers.push_back(std::move(espCpu));
        serializers.push_back(std::move(q2));
    }
    return serializers;
}

/// endregion </TTD>

/// region <SD card>

namespace
{
    AccessMode AccessOf(SdCardSpi::WriteMode mode)
    {
        switch (mode)
        {
            case SdCardSpi::WriteMode::Persist: return AccessMode::WriteThrough;
            case SdCardSpi::WriteMode::Off: return AccessMode::ReadOnly;
            default: return AccessMode::Session;
        }
    }
}  // namespace

bool PortDecoder_TSConf::InsertSdCard(const std::string& path, SdCardSpi::WriteMode mode, bool writeProtect)
{
    if (MediaManager* manager = _context->pMediaManager)
    {
        MediaSource source;
        source.path = path;
        InsertOptions options;
        options.access = AccessOf(mode);
        options.writeProtect = writeProtect;
        options.disposition = Disposition::Discard;
        const MediaResult result = manager->Insert(_sdSlot.Descriptor().id, source, options);
        if (!result.Ok())
            MLOGWARNING("PortDecoder_TSConf: SD card '%s' not inserted: %s", path.c_str(), result.message.c_str());
        return result.Ok();
    }
    const bool inserted = _sdCard.open(path, mode);
    _sdWriteProtect = writeProtect;
    UpdateSdStatus();
    return inserted;
}

bool PortDecoder_TSConf::InsertSdCard(std::unique_ptr<IBlockDevice> media, SdCardSpi::WriteMode mode, bool writeProtect)
{
    if (MediaManager* manager = _context->pMediaManager)
    {
        MediaSource source;
        source.type = MediaSourceType::Blank;
        InsertOptions options;
        options.writeProtect = writeProtect;
        options.disposition = Disposition::Discard;
        auto medium = MediaFormatRegistry::WrapBlock(source, AccessOf(mode), "memory", std::move(media));
        return manager->Insert(_sdSlot.Descriptor().id, std::move(medium), options).Ok();
    }
    const bool inserted = _sdCard.insert(std::move(media), mode);
    _sdWriteProtect = writeProtect;
    UpdateSdStatus();
    return inserted;
}

void PortDecoder_TSConf::EjectSdCard()
{
    if (MediaManager* manager = _context->pMediaManager)
    {
        EjectOptions options;
        options.disposition = Disposition::Discard;
        manager->Eject(_sdSlot.Descriptor().id, options);
        return;
    }
    _sdCard.close();
    UpdateSdStatus();
}

void PortDecoder_TSConf::UpdateSdStatus()
{
    // AVR register C: b3 card present, b2 write-protected (the slot's switches)
    _evoAvr.SetSdStatus(_sdCard.present(), _sdCard.present() && _sdWriteProtect);
}

PortDecoder_TSConf::SdSlot::SdSlot(PortDecoder_TSConf& owner) : _owner(owner)
{
    _descriptor.id = "sd.zc";
    _descriptor.kind = MediaKind::Block;
    _descriptor.label = "SD card (Z-Controller)";
    _descriptor.removable = true;
    _descriptor.swapDelayMs = 500;
    _descriptor.acceptsFolder = true;
    _descriptor.defaultAccess = AccessMode::Session;
    // TS-BIOS ("Boot Device: SD Z-contr") and Wild Commander read FAT32
    // straight from sector 0 (blockadvisory.h) - folder volumes are FAT32 and
    // a FAT16 image is refused (BUGS.md #1)
    _descriptor.defaultFs = FatType::Fat32;
    _descriptor.fsCompatibility = {FatType::Fat32};
    // For the same reason a folder becomes a volume from sector 0, with no MBR:
    // TS-BIOS then boots Wild Commander (boot.$C) from a dropped folder
    _descriptor.folderMbr = false;
    _descriptor.hasCardDetect = true;          // AVR register C bit 3
    _descriptor.hasWriteProtectSwitch = true;  // AVR register C bit 2
    _descriptor.tags = {"sd", "zcontroller", "primary", "boot"};
    _descriptor.aliases = {"sd"};
    _descriptor.guestName = "the SD card of TS-BIOS (Boot Device: SD Z-contr) and Wild Commander";
}

void PortDecoder_TSConf::SdSlot::Attach(Medium& medium)
{
    _owner._sdCard.attach(*medium.Block());
    _owner._sdCard.select(_owner._zc.IsSelected());
    _owner.UpdateSdStatus();
}

void PortDecoder_TSConf::SdSlot::Detach()
{
    _owner._sdCard.detach();
    _owner.UpdateSdStatus();
}

bool PortDecoder_TSConf::SdSlot::IsBusy() const
{
    return _owner._sdCard.busy();
}

void PortDecoder_TSConf::SdSlot::SetWriteProtectSwitch(bool on)
{
    _owner._sdWriteProtect = on;
    _owner.UpdateSdStatus();
}

/// endregion </SD card>

/// A CPU access that reached the drive (a register or the data word, not a
/// latch) freezes the Z80 for the IDE bus cycle: +1 / +2 / +3 T at 3.5 / 7 /
/// 14 MHz ([V] zclock.v ide_stall; hardware-spec §8.3). Off by default
/// 14 MHz: an I/O cycle to an "external" port - the AY (#FD with A15 = 1)
/// or the VG93 (#1F/#3F/#5F/#7F while it is open; not #FF) - freezes the CPU
/// clock for 8 fclk = 4 T, IN and OUT alike ([V] zclock.v:76-90, zports.v:344-345;
/// hardware-spec §11). TIM-2
void PortDecoder_TSConf::ApplyExternalIoStall(uint16_t port, PortArm arm)
{
    if (!(_ts.regs[TsConfReg::SysConfig] & 0x02)) [[likely]]
        return;
    // A VG93 register access inside vdos ends it: the same cycle starts the DOS stall, which wins (zclock.v:82-85
    // loads stall_count 4 for dos_stall), so FdcAccess's 4 fclk are all of it
    if (arm == PortArm::Fdc && _ts.vdos && (port & 0xFF) != 0xFF)
        return;
    const bool external = arm == PortArm::Ay || (arm == PortArm::Fdc && (port & 0xFF) != 0xFF);
    if (external && _context->pCore && _context->pCore->GetZ80())
        _context->pCore->GetZ80()->AddWaitStates(4);
}

/// DOS entry (the #3Dxx fetch) and vdos exit stop the CPU clock for 4 fclk ([V] zclock.v:75,84-85: dos_stall =
/// dos_on || vdos_off, "4 tacts 28MHz"), at every CPU speed: half a T at 3.5 MHz, 2 T at 14 MHz. TIM-7
void PortDecoder_TSConf::DosStall()
{
    if (!_context->pCore || !_context->pCore->GetZ80())
        return;
    const uint32_t multiplier = std::max<uint32_t>(_context->emulatorState.current_z80_frequency_multiplier, 1u);
    _context->pCore->GetZ80()->AddWaitTicks(4u * 256u * multiplier / 8u);  // a CPU clock is 256 ticks, 8 / multiplier fclk
}

void PortDecoder_TSConf::ApplyIdeStall()
{
    static constexpr uint8_t kStall[4] = {1, 2, 3, 3};
    if (!_context->config.ide_stall || !GetIdeAdapter().LastAccessReachedDrive())
        return;
    if (_context->pCore && _context->pCore->GetZ80())
        _context->pCore->GetZ80()->AddWaitStates(kStall[_ts.regs[TsConfReg::SysConfig] & 0x03]);
}

/// region <Sound DAC (hardware-spec §7)>

/// TS-Conf has no separate beeper: one 8-bit register feeds the board's PWM
/// output ([V] sound/sound.v). #FB writes the byte; an #FE write sets it to
/// #FF / #00 from bit 4 (bit 3 when the AVR's "beeper mux" setting selects the
/// tape out - off by default, not modeled); the last write wins. The shared
/// Covox device is that register here (all four channels: a mono DAC, its
/// state already travels in TTD), so the generic beeper stays silent on this
/// machine. Without a Covox in the config the beeper plays bit 4 instead
void PortDecoder_TSConf::DacWrite(uint8_t value)
{
    Covox* covox = _soundManager ? _soundManager->getCovox() : nullptr;
    if (!covox)
        return;
    for (uint16_t channel : {Covox::PORT_LEFT_A, Covox::PORT_LEFT_B, Covox::PORT_RIGHT_A, Covox::PORT_RIGHT_B})
        covox->portDeviceOutMethod(channel, value);
}

void PortDecoder_TSConf::PortFeOut(uint16_t port, uint8_t value, uint16_t pc)
{
    const bool dac = _soundManager && _soundManager->hasCovox();
    if (!dac)
    {
        Default_Port_FE_Out(port, value, pc);
        return;
    }

    // Default_Port_FE_Out without the beeper: border, tape MIC out
    _context->emulatorState.pFE = value;
    _context->emulatorState.border_attr = value & 0x07;
    _tape->handlePortOut(value);
    SetBorderFromPort(value & 0x07);
    DacWrite((value & 0x10) ? 0xFF : 0x00);
}

/// endregion </Sound DAC>
