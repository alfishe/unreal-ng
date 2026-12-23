#include "screen.h"
#include "ulacontention.h"
#include "emulator/readoutschanged.h"

#include <common/image/imagehelper.h>

#include <cassert>
#include <climits>
#include <cstring>
#include <iterator>
#include <fstream>
#include <iostream>

#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "common/video/videoutils.h"
#include "debugger/targets/gscardtarget.h"  // GSReportHostEvent (video_mode)
#include "emulator/video/screendigest.h"
#include "emulator/video/smoothmotion.h"
#include "emulator/video/atm/atmgeometry.h"
#include "emulator/video/atm/screenatm.h"
#include "emulator/video/gmx/gmxgeometry.h"
#include "emulator/video/p2666/p2666geometry.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/notifications.h"
#include "emulator/ports/models/profiboard.h"
#include "emulator/sound/soundmanager.h"
#include "stdafx.h"

/// region <Static methods>
std::string Screen::GetColorName(uint8_t color)
{
    static const char* colorNames[] = {"Black", "Blue", "Red", "Magenta", "Green", "Cyan", "Yellow", "White"};

    std::string result = colorNames[color & 0b0000'0111];

    return result;
}
/// endregion </Static methods>

/// region <Constructors / Destructors>

Screen::Screen(EmulatorContext* context)
{
    // Initialize pointers and basic state
    _context = context;
    _state = &_context->emulatorState;
    _system = _context->pCore;
    _cpu = _system ? _system->GetZ80() : nullptr;
    _memory = _context->pMemory;
    _logger = _context->pModuleLogger;

    // The model's raster rows (the generic ones, or the model's own)
    std::copy(std::begin(kGenericRasterDescriptors), std::end(kGenericRasterDescriptors), std::begin(rasterDescriptors));
    ApplyModelGeometry(_context->config.mem_model);

    // Initialize video control structure
    memset(&_vid, 0, sizeof(_vid));
    _vid.raster = raster[R_256_192];  // Default to standard ZX Spectrum raster
    _vid.mode = M_ZX48;               // Default to ZX48 mode
    _vid.mode_next = M_ZX48;
    _vid.t_next = 0;
    _vid.vptr = 0;
    _vid.xctr = 0;
    _vid.yctr = 0;
    _vid.ygctr = 0;
    _vid.buf = 0;
    _vid.flash = 0;
    _vid.line = 0;
    _vid.line_pos = 0;

    // Initialize the 256-entry programmable palette with ZX 16-color defaults.
    // Framebuffer format is RGBA8888 (LE uint32 = 0xAABBGGRR) - values MUST be
    // opaque. The previous 0x00RRGGBB defaults were transparent AND R/B-swapped,
    // which showed as green-only garbage (green survives both errors).
    // ATM extended modes render through the programmable palette held in
    // EmulatorState::atm.palette (port #FF writes; defaults equal this ZX table,
    // see AtmState::InitPalette), so they stay reprogrammable exactly like hardware.
    static const uint32_t defaultPalette[16] = {
        0xFF000000,  // 0: Black
        0xFFC72200,  // 1: Blue
        0xFF1628D6,  // 2: Red
        0xFFC733D4,  // 3: Magenta
        0xFF25C500,  // 4: Green
        0xFFC9C700,  // 5: Cyan
        0xFF2AC8CC,  // 6: Yellow
        0xFFCACACA,  // 7: White (normal)
        0xFF000000,  // 8: Black (bright)
        0xFFFB2B00,  // 9: Bright Blue
        0xFF1C33FF,  // A: Bright Red
        0xFFFC40FF,  // B: Bright Magenta
        0xFF2FF900,  // C: Bright Green
        0xFFFEFB00,  // D: Bright Cyan
        0xFF36FCFF,  // E: Bright Yellow
        0xFFFFFFFF   // F: White (bright)
    };
    memcpy(_vid.clut, defaultPalette, sizeof(defaultPalette));
    memset(_vid.clut + 16, 0x00, sizeof(_vid.clut) - sizeof(defaultPalette));

    // Initialize memory counters
    InitMemoryCounters();

    // Initialize remaining members
    _borderColor = 0;
    _mode = M_ZX48;
    _nullCallback = nullptr;
    _drawCallback = nullptr;
    _borderCallback = nullptr;
    _currentDrawCallback = nullptr;
    _prevTstate = 0;

    // Set Normal screen (Bank 5) mode by default
    _activeScreen = 0;
    _activeScreenMemoryOffset = _memory->RAMPageAddress(5);
}

Screen::~Screen()
{
    // The worker writes into the present slots: stop it before they go
    _temporal.reset();
    if (_framebuffer.memoryBuffer != nullptr)
    {
        DeallocateFramebuffer();
    }
}

/// endregion </Constructors / Destructors>

/// region <Initialization>

void Screen::Reset()
{
    // Set Normal screen (Bank 5) mode by default
    Memory* memory = _context->pMemory;
    if (memory)
    {
        _activeScreenMemoryOffset = memory->RAMPageAddress(5);
    }

    _activeScreen = 0;

    // Reset t-state cached
    _prevTstate = 0;
}

void Screen::InitFrame()
{
    // The video-state history of the frame that ends here is kept (and published) as the previous one
    if (_state)
        _videoWriteLog.BeginFrame(_state->frame_counter, CaptureVideoLatches());

    // A zxdlss toggle from another thread takes effect here, on the thread
    // that renders, never under a running renderer
    ApplyPlaneBRequest();

    _vid.buf ^= 0x00000001;  // Swap current video buffer
    _vid.t_next = 0;
    _vid.vptr = 0;
    _vid.yctr = 0;
    _vid.ygctr = UINT32_MAX;  // one before line 0: the graphics line counter advances first
    _vid.line = 0;      // Reset current render line
    _vid.line_pos = 0;  // Reset current render line position

    _vid.flash = _state->frame_counter & 0x10;  // Flash attribute changes each 16 frames

    InitRaster();
    InitMemoryCounters();
}

void Screen::InitRaster()
{
    if (_rasterDeferrals > 0)
    {
        _rasterDeferred = true;
        return;
    }
    DetectRaster();
}

Screen::RasterDeferral::RasterDeferral(Screen* screen) : _screen(screen)
{
    if (_screen)
        _screen->_rasterDeferrals++;
}

Screen::RasterDeferral::~RasterDeferral()
{
    if (!_screen || --_screen->_rasterDeferrals > 0 || !_screen->_rasterDeferred)
        return;
    _screen->_rasterDeferred = false;
    _screen->DetectRaster();
}

//
// Set appropriate video mode based on ports for current platform.
// Routing only: the per-model detection logic lives in the DetectMode*
// methods below (routed through DetectVideoMode), one per machine family.
//
void Screen::DetectRaster()
{
    // Check for null pointers before proceeding
    if (!_context || !_state)
    {
        // Log error and set to safe defaults
        if (_logger)
        {
            _logger->Error(_MODULE, _SUBMODULE,
                           "Screen::InitRaster called with null _context or _state, using defaults");
        }

        // Set to default ZX Spectrum 48K mode
        _vid.mode = M_ZX48;
        _vid.raster = raster[R_256_192];
        return;
    }

    VideoControl& video = _vid;

    /// region <Set current video mode>

    ApplyModelGeometry(_context->config.mem_model);

    // Per-model detection: port/config state -> (mode, raster)
    ModeSelection selection = DetectVideoMode(_context->config.mem_model);

    // If after all the configuration checks, we still have an invalid mode (M_NUL),
    // we need to set a valid default mode to prevent framebuffer allocation errors
    if (selection.mode == M_NUL)
    {
        // Default to ZX48 mode if we have an invalid mode
        // This ensures we always have a valid video mode for framebuffer allocation
        selection.mode = M_ZX48;
    }

    video.mode = selection.mode;
    video.raster = raster[selection.raster];

    /// endregion </Set current video mode>

    // Select renderer for the mode
    // Apply when the detected mode differs from the ACTIVE raster mode (_mode),
    // not merely from the previous detection result: the constructor defaults
    // (_mode/_vid.mode) can disagree with the model's base mode, and comparing
    // detection-to-detection left 48K/128K machines running with the Pentagon
    // raster and contention disabled.
    if (video.mode != _mode || selection.paperHidden != _paperHidden)
    {
        _paperHidden = selection.paperHidden;
        const VideoModeEnum from = _mode;
        SetVideoMode(video.mode);
        if (_mode != from)
            NoteVideoModeChange(from);

        /// region <Sanity checks>
#ifdef _DEBUG
        // 1. Frame duration from config must be at least the raster-defined frame
        // duration. Deliberately NOT skipped when configFrameDuration == 0: that
        // is the unconfigured case this check exists to catch. SetVideoMode
        // hands the value straight to UlaContention, where the floating-bus
        // lookups compute `t % configFrameDuration` - zero is a
        // modulo by zero on any model whose contention is enabled, and the
        // Scorpion cases that used to trip this only escaped it in Release
        // because M_SCORPION happens to disable contention. A context that
        // reaches here with 0 skipped Emulator::Init()'s
        // ApplyModelTimingDefaults; fix the context, not this check.
        if (_rasterState.configFrameDuration < _rasterState.maxFrameTiming)
        {
            std::string error = StringHelper::Format(
                "Screen::SetVideoMode config.frame: %d cannot be less than _rasterState.maxFrameTiming: %d",
                _rasterState.configFrameDuration, _rasterState.maxFrameTiming);
            throw std::logic_error(error);
        }
#endif  // _DEBUG
        /// endregion </Sanity checks>
    }
}

void Screen::NoteVideoModeChange(VideoModeEnum from)
{
    if (_context && _context->machineEventWatch) [[unlikely]]
        GSReportHostEvent(_context, GSCardEvent::VideoModeChange, static_cast<uint8_t>(_mode), static_cast<int>(from));
}

void Screen::NoteMachineModeCode(uint8_t code)
{
    const bool known = _machineModeKnown;
    const uint8_t from = _machineModeCode;
    _machineModeCode = code;
    _machineModeKnown = true;
    if (known && code != from)
        GSReportHostEvent(_context, GSCardEvent::VideoModeChange, code, from);
}

Screen::ModeSelection Screen::DetectVideoMode(MEM_MODEL model) const
{
    const EmulatorState& state = _context->emulatorState;

    switch (model)
    {
        case MM_SPECTRUM48:
            return DetectModeZX48(state);
        case MM_SPECTRUM128:
        case MM_PLUS2:
        case MM_PLUS2A:
        case MM_PLUS3:
            return DetectModeZX128(state);
        case MM_NEXT:
            return { M_NEXT, R_256_192 };
        case MM_PENTAGON:
            return DetectModePentagon(state);
        case MM_P2666:
            return DetectModeP2666(state);
        case MM_ATM450:
            return DetectModeATM1(state);
        case MM_ATM710:
            return DetectModeATM2(state);
        case MM_ATM3:
            return DetectModeATM3(state);
        case MM_PROFI:
        case MM_PROFI3:
            return DetectModeProfi(state);
        case MM_SCORP:
        case MM_PROFSCORP:
            return DetectModeScorpion(state);
        case MM_GMX:
            return DetectModeGMX(state);
        default:
            // Other models keep their current/legacy mode selection
            return DetectModeLegacy(state);
    }
}

Screen::ModeSelection Screen::DetectModeZX48(const EmulatorState& /*state*/) const
{
    return { M_ZX48, R_256_192 };
}

// Scorpion ZS-256 / ProfROM: Sinclair-matching 312-line x 224T raster with a
// discrete-logic ULA (1T border, no contention - see SetVideoMode). Without its
// own case the model fell through to DetectModeLegacy and inherited another
// machine's geometry and contention profile.
Screen::ModeSelection Screen::DetectModeScorpion(const EmulatorState& /*state*/) const
{
    return { M_SCORPION, R_256_192 };
}

Screen::ModeSelection Screen::DetectModeZX128(const EmulatorState& /*state*/) const
{
    return { M_ZX128, R_256_192 };
}

// Pentagon 128K: user-forced overscan (UI toggle) must survive the per-frame
// re-detection - without the flag a manual M_P384 selection is reverted to
// the model's base mode on the next frame. Guest-programmed AlCo modes
// (EFF7 bits) still take priority over the override.
Screen::ModeSelection Screen::DetectModePentagon(const EmulatorState& state) const
{
    VideoModeEnum mode = M_PENTAGON128K;
    RasterModeEnum rasterMode = R_256_192;

    if (_overscanForced)
    {
        mode = M_P384;
        rasterMode = R_384_304;
    }

    const uint8_t alco = state.pEFF7 & (EFF7_4BPP | EFF7_512 | EFF7_384 | EFF7_HWMC);
    if (alco != 0)
    {
        switch (alco)
        {
            case EFF7_4BPP: mode = M_P16; break;
            case EFF7_HWMC: mode = M_PMC; break;
            case EFF7_512:  mode = M_PHR; break;
            case EFF7_384:  mode = M_P384; rasterMode = R_384_304; break;

            default:
                // Several AlCo bits at once - unsupported combination
                mode = M_NUL;
                break;
        }
    }

    return { mode, rasterMode };
}

// ATM ZX-compatible base mode (all ATM detectors): standard ZX rendering
// (same DrawZX callback and 352x288 geometry as M_ZX128) but with ZX48-class
// timing. The ATM ULA preset is 69888 T/frame @ 224 T/line (reference
// unreal.ini PRESET.ATM1_2_3.5MHz), matching ApplyModelTimingDefaults;
// M_ZX128's authentic 70908/228 timing would exceed the ATM config frame and
// trip the SetVideoMode sanity check. Screen bank selection is mode-agnostic,
// so the 128K shadow screen still works.

// ATM 1 (ATM-TURBO v4.50): extended modes via aFE bits 5-6
Screen::ModeSelection Screen::DetectModeATM1(const EmulatorState& state) const
{
    VideoModeEnum mode = M_ZX48;
    RasterModeEnum rasterMode = R_256_192;

    const uint8_t atmMode = (state.atm.aFE >> 5) & 3;
    if (atmMode != FF77_ZX)
    {
        rasterMode = R_320_200;
        if (atmMode == aFE_16)
            mode = M_ATM16;
        else if (atmMode == aFE_MC)
            mode = M_ATMHR;
        else
            mode = M_NUL;
    }

    return { mode, rasterMode };
}
// ATM 2 (ATM-TURBO 2+ v7.10): extended modes via FF77 bits 0-2. FF77_TL is
// ATM3-only and yields M_NUL here (InitRaster falls it back to a valid mode).
Screen::ModeSelection Screen::DetectModeATM2(const EmulatorState& state) const
{
    VideoModeEnum mode = M_ZX48;
    RasterModeEnum rasterMode = R_256_192;

    const uint8_t atmMode = state.pFF77 & 7;
    if (atmMode != FF77_ZX)
    {
        rasterMode = R_320_200;
        switch (atmMode)
        {
            case FF77_16: mode = M_ATM16; break;
            case FF77_MC: mode = M_ATMHR; break;
            case FF77_TX: mode = M_ATMTX; break;
            default:      mode = M_NUL; break;
        }
    }

    return { mode, rasterMode };
}

// ATM 3 (ZX-Evo / PentEvo): FF77 selects the mode family first; the EFF7
// z-bits only apply within the ZX base mode (FF77 = 3). This is the actual
// BaseConf FPGA decode (alfishe/pentevo, fpga/baseconf/trunk/video/
// video_modedecode.v): pent_vmode = {pEFF7.0, pEFF7.5} - 2'b10 = 16-color
// 256x192 (ALCO, M_P16), 2'b01 = hardware multicolor (M_PMC), 2'b00 and the
// undefined 2'b11 = plain ZX. With any other FF77 value the ATM mode wins
// and the z-bits are ignored. M_P16/M_PMC keep the ZX raster: SetVideoMode
// swaps in the 312-line M_ZX48 descriptor for them on ATM3, so the frame
// stays 69888 T.
//
// xpeccy pentevo.c evoSetVideoMode instead composes a flat mode word
// `(pEFF7 & 0x20) | ((pEFF7 & 0x01) << 1) | (pFF77 & 7)`: the shift lands z0
// on top of FF77 bit 1, so its `case 0x13` (ALCO) is unreachable dead code -
// its own comment ("z5.z0.0.b2.b1.b0", z0 at bit 4) shows the intent.
// Implemented per the hardware, not per that bug.
Screen::ModeSelection Screen::DetectModeATM3(const EmulatorState& state) const
{
    VideoModeEnum mode = M_ZX48;
    RasterModeEnum rasterMode = R_256_192;

    const uint8_t atmMode = state.pFF77 & 7;
    if (atmMode != FF77_ZX)
    {
        rasterMode = R_320_200;
        switch (atmMode)
        {
            case FF77_16: mode = M_ATM16; break;
            case FF77_MC: mode = M_ATMHR; break;
            case FF77_TX: mode = M_ATMTX; break;
            case FF77_TL: mode = M_ATMTL; break;
            default:      mode = M_NUL; break;  // FF77 1/4/5 undefined on hardware
        }
    }
    else
    {
        // pent_vmode = {pEFF7.0 (z0), pEFF7.5 (z5)} - one-hot FPGA decode
        const uint8_t pentMode = ((state.pEFF7 & EFF7_4BPP) ? 0x02 : 0x00) |
                                 ((state.pEFF7 & EFF7_HWMC) ? 0x01 : 0x00);
        switch (pentMode)
        {
            case 0x02: mode = M_P16; break;  // ALCO: 16-color 256x192
            case 0x01: mode = M_PMC; break;  // hardware multicolor 256x192
            default:   break;                // 00 = ZX; 11 (both bits) undefined -> ZX
        }
    }

    return { mode, rasterMode };
}

// Profi: DFFD bit 7 selects the 512x240 hi-res mode; without it the model
// keeps its current/legacy mode selection
Screen::ModeSelection Screen::DetectModeProfi(const EmulatorState& state) const
{
    if (state.pDFFD & 0x80)
        return { M_PROFIHR, R_512_240 };

    return { M_PROFI, R_256_192 };
}

// GMX: #7EFD bit 3 selects the card's 640x200 extended mode (GMX design 2.5); without it the host Scorpion's raster
Screen::ModeSelection Screen::DetectModeGMX(const EmulatorState& state) const
{
    if (state.scorpion.p7EFD & 0x08)
        return { M_GMX, R_320_200 };

    // #00 bit 7 (ST/PENT): the Pentagon frame, 320 lines with 80 from INT to the active screen and the border
    // without strobing (GMX manual, the Pentagon scheme): the Pentagon 128 raster
    if (state.gmx.p00 & 0x80)
        return { M_PENTAGON128K, R_256_192 };

    return DetectModeScorpion(state);
}

// Pentagon 2.666 LE: gfx_mode = xx77[2:0] & 00 & EFF7.0 (PaE.vhd:1450, zx_main.vhd:250-409, hardware-reference.md
// §6.1). The ZX and Pentagon 16 colour modes keep the Pentagon raster; the board's visible window is the model's
// rows (ApplyModelGeometry). Any other gfx_mode has no case in zx_main: the colour register and the border flags keep
// their last values, the border logic keeps running - the frame shows the border colour (D-8: copied, not improved)
Screen::ModeSelection Screen::DetectModeP2666(const EmulatorState& state) const
{
    const uint8_t atm = state.p2666.pxx77 & 0x07;
    const bool z0 = (state.pEFF7 & 0x01) != 0;
    switch (atm)
    {
        case 0x03: return {z0 ? M_P16 : M_PENTAGON128K, R_256_192};
        case 0x00: if (!z0) return {M_ATM16, R_320_200}; break;
        case 0x02: if (!z0) return {M_ATMHR, R_320_200}; break;
        case 0x06: if (!z0) return {M_ATMTX, R_320_200}; break;
        default: break;
    }
    return {M_PENTAGON128K, R_256_192, true};
}

void Screen::ApplyModelGeometry(MEM_MODEL model)
{
    if (_geometryApplied && _geometryModel == model)
        return;
    _geometryApplied = true;
    _geometryModel = model;

    // Every model starts from the generic rows (a Screen whose model changed drops the previous model's)
    std::copy(std::begin(kGenericRasterDescriptors), std::end(kGenericRasterDescriptors), std::begin(rasterDescriptors));
    _borderMask = 0x07;
    _paperHidden = false;

    if (model == MM_P2666)
    {
        // The board's visible window around the Pentagon raster's paper (p2666geometry.h): the paper keeps the
        // Pentagon 128's line 80 / T 30 + 4 c fetch slot of the decoder's frame origin
        using namespace P2666Geometry;
        const RasterDescriptor zx = {kVisibleWidth, kVisibleHeight, 256, 192, kBorderLeft, kBorderTop, 448, 64, 32,
                                     kVSyncLines, kVBlankLines};
        rasterDescriptors[M_PENTAGON128K] = zx;
        rasterDescriptors[M_P16] = zx;
        // ATM: the window 16 T left of the ZX paper, side borders at the window's dot clock (2 / 4 px per T)
        rasterDescriptors[M_ATM16] = {static_cast<uint16_t>(2 * (kAtmWindowStartT + kAtmWindowT + kAtmBorderRightT)),
                                      kVisibleHeight, 320, kAtmLines, static_cast<uint16_t>(2 * kAtmWindowStartT),
                                      kBorderTop, 448, 64, 32, kVSyncLines, kVBlankLines};
        const RasterDescriptor hires = {static_cast<uint16_t>(4 * (kAtmWindowStartT + kAtmWindowT + kAtmBorderRightT)),
                                        kVisibleHeight, 640, kAtmLines, static_cast<uint16_t>(4 * kAtmWindowStartT),
                                        kBorderTop, 448, 64, 32, kVSyncLines, kVBlankLines};
        rasterDescriptors[M_ATMHR] = hires;
        rasterDescriptors[M_ATMTX] = hires;
        _borderMask = 0x0F;
    }
}

// Unknown/legacy models: keep the current mode, standard ZX raster
Screen::ModeSelection Screen::DetectModeLegacy(const EmulatorState& /*state*/) const
{
    return { _vid.mode, R_256_192 };
}

void Screen::InitMemoryCounters()
{
    // Reset video memory changed flag if state is available
    if (_state)
    {
        _state->video_memory_changed = false;
    }
}

/// endregion </Initialization>

void Screen::SetVideoMode(VideoModeEnum mode)
{
    // Overscan always starts centred (the symmetric crop), whoever turns it on: the GUI, an action, or the guest's own
    // EFF7 384 bit. A caller asking for another crop sets it after the switch; leaving overscan shows the full frame
    const bool wasOverscan = _mode == M_P384;
    if (mode == M_P384 && !wasOverscan)
        SetDisplayViewport(ViewportPresets::SYMMETRIC_HORIZONTAL);
    else if (mode != M_P384 && wasOverscan)
        SetDisplayViewport(ViewportPresets::FULL_OVERSCAN);
    _mode = mode;
    _nullCallback = _drawCallbacks[M_NUL];
    _drawCallback = _drawCallbacks[_mode];
    _borderCallback = _drawCallbacks[M_BRD];

    /// region <Calculate raster values>

    /// Note!: all timings are in t-states, although raster descriptor has pixels as UOM. So recalculation is required
    // For M_P384 overscan mode, use Pentagon timing for all calculations
    // Only the framebuffer size differs - timing must be identical to Pentagon
    // ATM3 AlCo modes (EFF7 z0/z5 -> M_P16/M_PMC): the Pentagon-class
    // descriptors carry a 320-line / 71680 T frame, but the ZX-Evo BaseConf
    // sync generator never leaves the ATM 312-line / 69888 T raster (xpeccy
    // evoSetVideoMode swaps the pixel fetcher only, never the sync). M_ZX48
    // is the matching 312-line descriptor with identical geometry (352x288
    // frame, 256x192 window at 48,48, 448 px/line) - without the swap the
    // 71680 T maxFrameTiming would trip the config.frame sanity check.
    const RasterDescriptor& timingDescriptor = GetTimingDescriptor(_mode);

    /// region <Config values>
    _rasterState.configFrameDuration = _context->config.frame;
    /// endregion </Config values>

    /// region <Frame timings>

    _rasterState.pixelsPerLine = timingDescriptor.pixelsPerLine;
    _rasterState.tstatesPerLine = _rasterState.pixelsPerLine / _rasterState.pixelsPerTState;
    _rasterState.maxFrameTiming =
        _rasterState.tstatesPerLine *
        (timingDescriptor.vSyncLines + timingDescriptor.vBlankLines + timingDescriptor.fullFrameHeight);

    /// endregion </Frame timings>

    /// region <Vertical timings>

    // Invisible blank area on top
    _rasterState.blankAreaStart = 0;
    _rasterState.blankAreaEnd =
        _rasterState.tstatesPerLine * (timingDescriptor.vSyncLines + timingDescriptor.vBlankLines) - 1;

    // Top border
    _rasterState.topBorderAreaStart = _rasterState.blankAreaEnd + 1;
    _rasterState.topBorderAreaEnd =
        _rasterState.topBorderAreaStart + _rasterState.tstatesPerLine * timingDescriptor.screenOffsetTop - 1;

    // Screen + side borders
    _rasterState.screenAreaStart = _rasterState.topBorderAreaEnd + 1;
    _rasterState.screenAreaEnd =
        _rasterState.screenAreaStart + _rasterState.tstatesPerLine * timingDescriptor.screenHeight - 1;

    // Bottom border
    _rasterState.bottomBorderAreaStart = _rasterState.screenAreaEnd + 1;
    _rasterState.bottomBorderAreaEnd =
        _rasterState.bottomBorderAreaStart +
        _rasterState.tstatesPerLine *
            (timingDescriptor.fullFrameHeight - timingDescriptor.screenHeight - timingDescriptor.screenOffsetTop) -
        1;

    /// endregion </Vertical timings>

    /// region <Horizontal timings>

    // Same line origin as the renderer (CreateTstateLUT, ScreenAtm, ScreenProfi):
    // T 0 is the first left-border T, horizontal blank/sync closes the line
    const LineGeometry line = GetLineGeometry(_mode, timingDescriptor);
    _rasterState.paperDotsPerT = line.paperDotsPerT;

    _rasterState.leftBorderAreaStart = 0;
    _rasterState.leftBorderAreaEnd = static_cast<uint8_t>(line.paperStartT - 1);

    _rasterState.screenLineAreaStart = static_cast<uint8_t>(line.paperStartT);
    _rasterState.screenLineAreaEnd = static_cast<uint8_t>(line.paperStartT + line.paperTCount - 1);

    _rasterState.rightBorderAreaStart = static_cast<uint8_t>(_rasterState.screenLineAreaEnd + 1);
    _rasterState.rightBorderAreaEnd = static_cast<uint8_t>(line.visibleTCount - 1);

    _rasterState.blankLineAreaStart = static_cast<uint8_t>(line.visibleTCount);
    _rasterState.blankLineAreaEnd = static_cast<uint8_t>(_rasterState.tstatesPerLine - 1);

    /// endregion </Horizontal timings>

    /// endregion </Calculate raster values>

    /// region <Model-specific ULA behavior>
    // Set border update granularity and contention per model.
    // Derived from MiSTer HDL ula.sv:
    //   Pentagon (!mZX): border updated every HC cycle (1T), no contention
    //   ZX-48K/128K (mZX): border latched every 8 HC (4T), contention active
    switch (mode)
    {
        case M_PENTAGON128K:
        case M_PMC:
        case M_P16:
        case M_P384:  // Pentagon overscan - same ULA behavior as standard Pentagon
        case M_PHR:
        case M_SCORPION:  // Scorpion ZS-256 - discrete-logic ULA, contention-free
        case M_PROFI:     // Profi - discrete-logic ULA, no contention
        case M_PROFIHR:
        case M_GMX:       // the GMX extended mode on the Scorpion board
            _rasterState.borderUpdateTStates = 1;
            _rasterState.contentionEnabled = false;
            _rasterState.fetchType = ULA_DISCRETE_LOGIC;
            break;
        case M_ZX48:
        case M_ZX128:
        default:
        {
            // Only the Sinclair machines have the Ferranti ULA. Clones showing a
            // ZX-compatible or extended mode (ATM ZX mode is M_ZX48) keep their
            // discrete, contention-free video logic.
            const MEM_MODEL model = _context ? _context->config.mem_model : MM_SPECTRUM48;
            const bool ferranti = (model == MM_SPECTRUM48 || model == MM_SPECTRUM128 || model == MM_PLUS2 ||
                                   model == MM_PLUS2A || model == MM_PLUS3 || model == MM_NEXT) &&
                                  !_context->emulatorState.hw_contention_disabled &&
                                  !(model == MM_NEXT && _context->emulatorState.ula_timing_class == 4);  // the Pentagon family has none
            _rasterState.borderUpdateTStates = ferranti ? 4 : 1;
            _rasterState.contentionEnabled = ferranti;
            _rasterState.fetchType = ferranti ? ULA_FERRANTI : ULA_DISCRETE_LOGIC;
            break;
        }
    }
    /// endregion </Model-specific ULA behavior>

    // Push raster timing + contention flag to the standalone ULA contention component
    if (_context && _context->pUlaContention)
    {
        ContentionRaster cr;
        cr.configFrameDuration = _rasterState.configFrameDuration;
        cr.screenAreaStart = _rasterState.screenAreaStart;
        cr.screenAreaEnd = _rasterState.screenAreaEnd;
        cr.tstatesPerLine = _rasterState.tstatesPerLine;
        cr.screenLineAreaStart = _rasterState.screenLineAreaStart;
        cr.screenLineAreaEnd = _rasterState.screenLineAreaEnd;
        _context->pUlaContention->UpdateRaster(cr);
        _context->pUlaContention->SetContentionEnabled(_rasterState.contentionEnabled);
        _context->pUlaContention->SetFetchType((UlaFetchType)_rasterState.fetchType);

        // +2A/+3: the Amstrad gate array, not the Ferranti ULA (its own pattern, contended pages 4-7 in any
        // slot, no I/O contention, #0FFD floating bus). The slots were mapped before this rule was known
        const MEM_MODEL model = _context->config.mem_model;
        _context->pUlaContention->SetGateArray(model == MM_PLUS3 || model == MM_PLUS2A ||
                                               (model == MM_NEXT && _context->emulatorState.ula_timing_class == 3));
        if (_context->pMemory)
            _context->pMemory->RefreshSlotContention();

        // The CPU's memory interface follows the contention rule (plain or contended, same Fast/Debug)
        if (_context->pCore)
            _context->pCore->SelectMemoryInterface();
    }

    // Allocate framebuffer
    const uint8_t* const bufferBefore = _framebuffer.memoryBuffer;
    const uint16_t widthBefore = _framebuffer.width;
    const uint16_t heightBefore = _framebuffer.height;
    AllocateFramebuffer(_mode);
    const bool sameFrame = bufferBefore != nullptr && bufferBefore == _framebuffer.memoryBuffer &&
                           widthBefore == _framebuffer.width && heightBefore == _framebuffer.height;

    // Notify consumers that the video mode changed. JUSTIFICATION: mode
    // switches are not only UI-driven - guest software switches modes by
    // port writes (Pentagon AlCo via EFF7, Profi via DFFD, ATM via FF77,
    // GMX), detected by InitRaster mid-emulation on the emulation thread.
    // Framebuffer geometry (and, for size-changing switches, the buffer
    // address) is different afterwards; a GUI consumer with cached
    // dimensions has CopyPresentedFramebuffer rejecting every copy (dst too
    // small) and freezes on the last frame. Consumers must re-attach.
    // Skipped during construction (pEmulator not wired yet). Not announced when the frame is the same buffer of
    // the same size: nothing to re-attach, and the GUI's re-attach blanks its picture for a moment (a guest that
    // switches the mode mid-frame made it flicker)
    if (!sameFrame)
        PostVideoModeChanged();

#ifdef _DEBUG
    MLOGINFO("%s", DumpRasterState().c_str());
#endif  // _DEBUG

    // Mode and latches after the port write that asked for this (logged only when they changed)
    NoteVideoWrite();
}

/// Set active ZX-Spectrum screen
/// @param screen Normal screen (RAM page 5) or Shadow screen (RAM page 7)
void Screen::SetActiveScreen(SpectrumScreenEnum screen)
{
    Memory& memory = *_context->pMemory;

    uint8_t* activeScreenMemoryOffset = memory.RAMPageAddress(5);  // RAM Page 5 is used for default / normal screen
    switch (screen)
    {
        case SCREEN_NORMAL:  // Normal screen (RAM Page 5)
            activeScreenMemoryOffset = memory.RAMPageAddress(5);
            break;
        case SCREEN_SHADOW:  // Shadow screen (RAM Page 7)
            activeScreenMemoryOffset = memory.RAMPageAddress(7);
            break;
        default:
            MLOGERROR("Screen::SetActiveScreen - Invalid screen mode specified %d. Only 0=Normal, 1=Shadow are valid",
                      screen);
            assert("Invalid screen");
            break;
    }

    // Record screen switch for frame-end notification (zero overhead if HUD disabled)
    if (static_cast<uint8_t>(screen) != _activeScreen && _feature_hud_enabled)
    {
        if (_screenSwitchCount < 255) ++_screenSwitchCount;
    }

    _activeScreen = screen;
    _activeScreenMemoryOffset = activeScreenMemoryOffset;
    NoteVideoWrite();
}

/// Set current border color
/// \param color
void Screen::SetBorderColor(uint8_t color)
{
    // Flush/Render all pending pixels using the CURRENT (old) border color
    // up to the exact CPU T-state of the I/O port write.
    // This fixes pixel-perfect multicolor effects (raster bars) across all models.
    UpdateScreen();

    // Bits [0:2] carry the border color (bit 3 the bright bit on machines with a 16 colour border)
    _borderColor = color & _borderMask;
    NoteVideoWrite();
}

videomap::VideoLatches Screen::CaptureVideoLatches() const
{
    videomap::VideoLatches l;
    l.mode = static_cast<uint8_t>(_mode);
    l.borderIndex = _borderColor;
    l.activeScreen = _activeScreen;
    if (_state)
    {
        l.p7FFD = _state->p7FFD;
        l.pEFF7 = _state->pEFF7;
        l.pFF77 = _state->pFF77;
        l.pDFFD = _state->pDFFD;
        l.aFE = _state->atm.aFE;
        l.pFE = _state->pFE;
        l.borderAttr = _state->border_attr;
        l.atmBorderBright = _state->atm.borderBright;
        if (_context->config.mem_model == MM_GMX)
            l.scrollStart = static_cast<uint16_t>(GmxGeometry::ScrollStart(_state->gmx.p7AFD, _state->gmx.p7CFD));
    }
    CaptureFamilyLatches(l);
    return l;
}

/// After a port handler changed video state: note the latches with the frame T (videowritelog.h)
void Screen::NoteVideoWrite()
{
    if (!_context || !_state || !_context->pCore || !_context->pCore->GetZ80())
        return;
    // Beeper sound writes #FE thousands of times a frame with the same border: compare first, T only on a change
    const videomap::VideoLatches latches = CaptureVideoLatches();
    if (_videoWriteLog.Changes(latches))
        _videoWriteLog.Record(GetCurrentTstate(), latches, _context->pPortDecoder ? _context->pPortDecoder->IoPc() : 0);
}

void Screen::NoteVideoTableWrite(videomap::VideoTable table, uint32_t address)
{
    if (!_context || !_state || !_context->pCore || !_context->pCore->GetZ80())
        return;
    _videoWriteLog.RecordTable(table, GetCurrentTstate(), address,
                               _context->pPortDecoder ? _context->pPortDecoder->IoPc() : 0);
}

VideoModeEnum Screen::GetVideoMode()
{
    return _mode;
}

uint8_t Screen::GetActiveScreen()
{
    return _activeScreen;
}

uint8_t Screen::GetBorderColor()
{
    return _borderColor;
}

void Screen::SetPrevTstate(uint32_t tstate)
{
    _prevTstate = tstate;
    if (_context && _context->pCore && _context->pCore->GetZ80())
        _stepEndCpuT = _context->pCore->GetZ80()->t;
}

uint32_t Screen::GetCurrentTstate()
{
    Z80* cpu = _context->pCore->GetZ80();
    EmulatorState& state = _context->emulatorState;

    // Z80 runs at scaled speed (multiplied by speed multiplier: 1x, 2x, 4x, 8x, 16x)
    // but ULA/screen expects unscaled t-states based on base 3.5MHz clock
    // Video signal timing is independent of CPU speed
    uint32_t scaledTstate = cpu->t;
    uint32_t unscaledTstate = state.CpuToBaseT(scaledTstate);

    return unscaledTstate;
}

///
/// Convert whole ZX-Spectrum screen to RGBA framebuffer
///
void Screen::RenderOnlyMainScreen()
{
    // No default implementation
    return;
}

/// @brief Render entire screen in a single pass when ScreenHQ=OFF
/// Called by MainLoop::OnFrameEnd() to provide batch rendering when per-t-state
/// rendering is bypassed. Base implementation uses RenderOnlyMainScreen;
/// ScreenZX overrides this with RenderScreen_Batch8 for optimal performance.
void Screen::RenderFrameBatch()
{
    // Default: fall back to simple full-screen render
    // ScreenZX overrides with optimized RenderScreen_Batch8()
    RenderOnlyMainScreen();
}

/// @brief Update cached feature flag state from FeatureManager
/// This is called automatically by FeatureManager::onFeatureChanged() whenever
/// any feature state changes. Components cache flags for performance.
void Screen::UpdateFeatureCache()
{
    if (_context && _context->pFeatureManager)
    {
        _feature_screenhq_enabled = _context->pFeatureManager->isEnabled(Features::kScreenHQ);
        _feature_hud_enabled = _context->pFeatureManager->isEnabled(Features::kHud);
        // Low-latency video: the targets move by the audio path's delay, so the frame clock starts again (a cut, not
        // seconds of slewing towards the new time)
        const bool lowLatency = _context->pFeatureManager->isEnabled(Features::kLowLatency);
        if (_lowLatency.exchange(lowLatency, std::memory_order_acq_rel) != lowLatency)
            _frameClockResetPending.store(true, std::memory_order_release);
        // Called on the thread that changed the feature: record the wish only.
        // Resizing the buffer or swapping the renderer here raced the emulation
        // thread drawing into plane B (freed or reallocated under the writer).
        _planeBWanted.store(_context->pFeatureManager->isEnabled(Features::kZXDLSS), std::memory_order_release);
    }
}

void Screen::ApplyPlaneBRequest()
{
    const bool wanted = _planeBWanted.load(std::memory_order_acquire);
    if (wanted != _planeBEnabled)
        SetPlaneBEnabled(wanted);
}

void Screen::SetPlaneBEnabled(bool enabled)
{
    _planeBEnabled = enabled;
    ResizePlaneB();
}

void Screen::ResizePlaneB()
{
    if (_planeBEnabled)
    {
        _planeB.assign(static_cast<size_t>(_framebuffer.width) * _framebuffer.height, 0);
    }
    else
    {
        _planeB.clear();
        _planeB.shrink_to_fit();
    }
}

uint16_t* Screen::GetPlaneB(size_t* count)
{
    if (count)
        *count = _planeBEnabled ? _planeB.size() : 0;
    return _planeBEnabled && !_planeB.empty() ? _planeB.data() : nullptr;
}

bool Screen::CopyPresentedPlaneB(std::vector<uint16_t>& dst)
{
    std::lock_guard<std::mutex> lock(_presentMutex);
    size_t index = 0;
    if (!PresentedSlotLocked(&index) || _presentPlaneB[index].empty())
        return false;
    dst = _presentPlaneB[index];
    return true;
}

void Screen::RefreshMemoryPointers()
{
    // Refresh _activeScreenMemoryOffset after memory migration
    // This pointer becomes stale when Memory migrates between heap and shared memory
    if (_memory)
    {
        // Re-fetch pointer for currently active screen (Bank 5 or 7)
        uint8_t ramPage = (_activeScreen == SCREEN_SHADOW) ? 7 : 5;
        _activeScreenMemoryOffset = _memory->RAMPageAddress(ramPage);
    }
}

void Screen::SaveScreen()
{
    ImageHelper::SaveFrameToPNG_Async(_framebuffer.memoryBuffer, _framebuffer.memoryBufferSize, _framebuffer.width,
                                      _framebuffer.height);
}

void Screen::SaveZXSpectrumNativeScreen()
{
    uint8_t* buffer = _memory->MapZ80AddressToPhysicalAddress(0x4000);
    uint8_t bank = static_cast<uint8_t>(_memory->GetRAMPageFromAddress(buffer));
    int frameNumber = static_cast<int>(_state->frame_counter);

    Logger::UnmuteSilent();
    MLOGDEBUG("Saving ZX Native screen: RAN%d (0x%08x)", bank, buffer);
    Logger::MuteSilent();

    ImageHelper::SaveZXSpectrumNativeScreen(buffer, frameNumber);
}

/// region <Framebuffer related>

/// Framebuffer clear: OPAQUE black. The format is RGBA8888 (0xAABBGGRR) and
/// must never expose transparency - consumers (DeviceScreen, videowall tiles)
/// wrap the raw buffer with alpha honored. A 0x00-alpha clear (memset) left
/// freshly allocated/switched buffers fully transparent and the window
/// background flashed through until each pixel was redrawn (the ATM BIOS
/// reprograms FF77 several times at boot, so every mode switch re-cleared).
static void ClearFramebufferOpaque(uint8_t* buffer, size_t sizeBytes)
{
    uint32_t* pixels = reinterpret_cast<uint32_t*>(buffer);
    const size_t count = sizeBytes / RGBA_SIZE;
    for (size_t i = 0; i < count; i++)
        pixels[i] = 0xFF000000u;
}

void Screen::AllocateFramebuffer(VideoModeEnum mode)
{
    // Buffer already allocated for the selected video mode
    if (_framebuffer.memoryBuffer != nullptr && _framebuffer.videoMode == mode)
    {
        return;
    }

    // Same-size mode switch (e.g. M_ZX48 <-> M_ZX128 <-> M_PENTAGON128K, all
    // 352x288): KEEP the existing buffers. JUSTIFICATION: consumers hold raw
    // framebuffer pointers without locks (DeviceScreen's live QImage wrap,
    // videowall tiles); reallocating identical-size buffers frees memory the
    // GUI thread may be reading mid-paint - a use-after-free with zero upside.
    // Different-size switches still reallocate (unavoidable) and are covered
    // by the NC_VIDEO_MODE_CHANGED re-attach.
    if (_framebuffer.memoryBuffer != nullptr && mode < M_MAX)
    {
        const RasterDescriptor& rd = rasterDescriptors[mode];
        size_t newSize = (size_t)rd.fullFrameWidth * rd.fullFrameHeight * RGBA_SIZE;

        if (newSize != 0 && newSize == _framebuffer.memoryBufferSize)
        {
            _framebuffer.videoMode = mode;
            // The same frame layout (the usual case: Pentagon <-> AlCo, ZX <-> 128K, the TS modes): only the label
            // changes. A guest switches it mid-frame by a port write (zifi.spg: three times a frame), and the lines
            // the beam already drew and the presented frames are valid pictures - clearing them left a black frame
            if (_framebuffer.width == rd.fullFrameWidth && _framebuffer.height == rd.fullFrameHeight)
                return;
            _framebuffer.width = rd.fullFrameWidth;
            _framebuffer.height = rd.fullFrameHeight;
            ClearFramebufferOpaque(_framebuffer.memoryBuffer, _framebuffer.memoryBufferSize);

            // The present queue holds the external picture while one is shown
            if (IsExternalPictureActive())
                return;
            std::unique_lock<std::mutex> lock(_presentMutex);
            WaitSlotUnpinnedLocked(lock, PRESENT_SLOTS);
            for (size_t i = 0; i < PRESENT_SLOTS; i++)
            {
                if (_presentSlots[i])
                    ClearFramebufferOpaque(_presentSlots[i], _presentBufferSize);
                _presentSlotQueuedIn[i] = 0;
                NewSlotContentLocked(i);
            }
            _presentLatchCounter = 0;
            return;
        }
    }

    // Deallocate existing framebuffer memory
    DeallocateFramebuffer();

    bool isUnknownVideoMode = false;
    switch (mode)
    {
        case M_ZX48:
        case M_ZX128:
        case M_PENTAGON128K:
        case M_PMC:
        case M_P16:
        case M_P384:  // Pentagon 384x304 overscan mode
        case M_PHR:
        case M_ATM16:   // ATM EGA 16-color 320x200
        case M_ATMHR:   // ATM Hardware Multicolor 640x200
        case M_ATMTX:   // ATM Text 80x25 (640x200)
        case M_ATMTL:   // ATM3 Linear Text
        case M_PROFI:   // Profi standard / hi-res
        case M_PROFIHR:
        case M_GMX:     // GMX 640x200 (ScreenGmx)
        case M_SCORPION:  // Scorpion ZS-256 (reached with a new size when the GMX leaves its 640x200 mode)
        case M_TS16:    // TS-Conf (ScreenTSConf)
        case M_TS256:
        case M_TSTX:
        case M_TSZX:
        case M_SPRINTER:  // Sprinter (ScreenSprinter)
        case M_NEXT:      // ZX Spectrum Next (ScreenNext)
            break;
        default:
            MLOGWARNING("AllocateFramebuffer: Unknown video mode");

            isUnknownVideoMode = true;
            break;
    }

    if (!isUnknownVideoMode)
    {
        const RasterDescriptor& rasterDescriptor = rasterDescriptors[mode];

        _framebuffer.videoMode = mode;
        _framebuffer.width = rasterDescriptor.fullFrameWidth;
        _framebuffer.height = rasterDescriptor.fullFrameHeight;

        // Calculate required buffer size and allocate memory
        _framebuffer.memoryBufferSize = _framebuffer.width * _framebuffer.height * RGBA_SIZE;
        _framebuffer.memoryBuffer = new uint8_t[_framebuffer.memoryBufferSize];

        // Clear the whole framebuffer (opaque black - see ClearFramebufferOpaque)
        ClearFramebufferOpaque(_framebuffer.memoryBuffer, _framebuffer.memoryBufferSize);

        // Plane B follows the framebuffer geometry
        ResizePlaneB();

        // Allocate the matching presentation (latched) buffer.
        // _presentBufferSize is the authoritative size for cross-thread readers
        // and changes only together with the buffer, under the mutex - readers
        // must never trust _framebuffer.memoryBufferSize, which is published
        // outside the lock during mode switches.
        // (not while an external picture is shown: the queue is sized for it)
        if (!IsExternalPictureActive())
        {
            std::unique_lock<std::mutex> lock(_presentMutex);
            ResizePresentSlotsLocked(lock, _framebuffer.memoryBufferSize);
        }

#ifdef _DEBUG
        MLOGINFO("Framebuffer allocated");

        static char videoModeInfo[200];
        DumpFramebufferInfo(videoModeInfo, sizeof(videoModeInfo));
        MLOGINFO(videoModeInfo);
#endif
    }
    else
    {
        MLOGERROR("Unable to allocate framebuffer, unknown video mode");
        throw new std::logic_error("Unable to allocate framebuffer, unknown video mode");
    }
}

void Screen::DeallocateFramebuffer()
{
    if (_framebuffer.memoryBuffer != nullptr)
    {
        delete[] _framebuffer.memoryBuffer;
        _framebuffer.memoryBuffer = nullptr;
        _framebuffer.memoryBufferSize = 0;
    }

    {
        std::unique_lock<std::mutex> lock(_presentMutex);
        WaitSlotUnpinnedLocked(lock, PRESENT_SLOTS);
        for (size_t i = 0; i < PRESENT_SLOTS; i++)
        {
            delete[] _presentSlots[i];
            _presentSlots[i] = nullptr;
            _presentPlaneB[i].clear();
        }
        _presentBufferSize = 0;
        _presentLatchCounter = 0;
    }
}

void Screen::ResizePresentSlotsLocked(std::unique_lock<std::mutex>& lock, size_t size)
{
    // No ring (SetPresentRing(false)): no slots, so the latch at every frame end copies nothing
    _presentRingOff = !PresentRing();
    if (_presentRingOff)
        size = 0;
    WaitSlotUnpinnedLocked(lock, PRESENT_SLOTS);
    for (size_t i = 0; i < PRESENT_SLOTS; i++)
    {
        delete[] _presentSlots[i];
        _presentSlots[i] = size ? new uint8_t[size] : nullptr;
        if (_presentSlots[i])
            ClearFramebufferOpaque(_presentSlots[i], size);
        _presentPlaneB[i].clear();
        _presentSlotProcessed[i] = false;
        _presentSlotQueuedIn[i] = 0;
        NewSlotContentLocked(i);
        _presentSlotShown[i] = false;
        _presentSlotReport[i] = zxdlss::FrameReport{};
        _presentSlotGeometry[i] = PictureGeometry{};
        ResetSlotTimingLocked(i);
    }
    _presentBufferSize = size;
    _presentLatchCounter = 0;
    _frameClockResetPending.store(true, std::memory_order_release);
}

/// region <Frame geometry>

PictureRect Screen::WorkingWindow() const
{
    const uint16_t width = _framebuffer.width;
    const uint16_t height = _framebuffer.height;
    const VideoModeEnum mode = _framebuffer.videoMode;
    if (mode < M_MAX)
    {
        const RasterDescriptor& rd = rasterDescriptors[mode];
        const bool fits = rd.screenWidth > 0 && rd.screenHeight > 0 &&
                          static_cast<uint32_t>(rd.screenOffsetLeft) + rd.screenWidth <= width &&
                          static_cast<uint32_t>(rd.screenOffsetTop) + rd.screenHeight <= height;
        if (fits)
            return PictureRect{rd.screenOffsetLeft, rd.screenOffsetTop, rd.screenWidth, rd.screenHeight};
    }
    // No descriptor row (or one that does not fit the frame): the whole frame is the picture
    return PictureRect{0, 0, width, height};
}

PictureGeometry Screen::DescribeNativeFrame() const
{
    PictureGeometry g;
    g.width = _framebuffer.width;
    g.height = _framebuffer.height;
    g.stride = static_cast<uint32_t>(g.width) * RGBA_SIZE;
    g.screenWindow = WorkingWindow();
    g.contentWindow = ContentWindow();
    g.videoMode = _framebuffer.videoMode;
    g.source = FrameSource::Native;
    g.frameNumber = _context ? _context->emulatorState.frame_counter : 0;
    return g;
}

PictureGeometry Screen::DescribeExternalFrame() const
{
    return DescribeExternalFrame(_context ? _context->emulatorState.frame_counter : 0);
}

PictureGeometry Screen::DescribeExternalFrame(uint64_t frameNumber) const
{
    PictureGeometry g;
    g.width = _external.width;
    g.height = _external.height;
    g.stride = static_cast<uint32_t>(g.width) * RGBA_SIZE;
    g.screenWindow = PictureRect{0, 0, g.width, g.height};  // the card's picture has no border: all of it is the picture
    g.videoMode = M_NUL;
    g.source = FrameSource::External;
    g.frameNumber = frameNumber;
    return g;
}

bool Screen::CaptureCurrentFrame(FrameSnapshot& out) const
{
    const FramebufferDescriptor& fb = IsExternalPictureActive() ? _external : _framebuffer;
    if (fb.memoryBuffer == nullptr || fb.width == 0 || fb.height == 0)
        return false;
    out.geometry = IsExternalPictureActive() ? DescribeExternalFrame() : DescribeNativeFrame();
    out.pixels.assign(fb.memoryBuffer, fb.memoryBuffer + static_cast<size_t>(out.geometry.stride) * out.geometry.height);
    return true;
}

bool Screen::SnapshotLive(FrameSnapshot& out, bool emulationParked, uint32_t timeoutMs)
{
    if (emulationParked)
    {
        if (!CaptureCurrentFrame(out))
            return false;
        // Where the beam stopped: the pixels it has not reached are still the previous frame's
        if (_context && _context->pCore && _context->pCore->GetZ80() && out.geometry.source == FrameSource::Native)
        {
            const uint64_t tacts = _context->emulatorState.AudioTstate(_context->pCore->GetZ80()->t);
            const uint32_t perLine = GetTstatesPerLine();
            out.geometry.beamTstate = static_cast<int32_t>(tacts);
            out.geometry.beamLine = perLine ? static_cast<int32_t>(tacts / perLine) : -1;
            out.geometry.partial = IsScreenHQEnabled() && tacts > 0 && tacts < GetMaxFrameTiming();
        }
        return true;
    }

    std::lock_guard<std::mutex> oneAtATime(_liveRequestMutex);
    std::unique_lock<std::mutex> lock(_liveMutex);
    _liveDone = false;
    _liveOk = false;
    _livePending.store(true, std::memory_order_release);
    if (!_liveCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return _liveDone; }))
    {
        _livePending.store(false, std::memory_order_release);  // under the lock: the server takes it too
        return false;
    }
    if (!_liveOk)
        return false;
    out = std::move(_liveResult);
    return true;
}

void Screen::ServeLiveRequest()
{
    if (!_livePending.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(_liveMutex);
    if (!_livePending.exchange(false, std::memory_order_acq_rel))
        return;  // the waiter gave up in between
    _liveOk = CaptureCurrentFrame(_liveResult);
    _liveDone = true;
    _liveCv.notify_all();
}

bool Screen::SnapshotPresented(FrameSnapshot& out)
{
    std::lock_guard<std::mutex> lock(_presentMutex);
    if (_presentRingOff)
        return CaptureCurrentFrame(out);  // no ring: the frame as drawn (SetPresentRing)
    size_t index = 0;
    const uint8_t* slot = PresentedSlotLocked(&index);
    if (!slot)
        return false;
    const PictureGeometry& g = _presentSlotGeometry[index];
    // Nothing latched into the slot yet (geometry empty), or a slot that does not match the buffer
    if (g.width == 0 || g.height == 0 || static_cast<size_t>(g.stride) * g.height != _presentBufferSize)
        return false;
    out.pixels.assign(slot, slot + _presentBufferSize);
    out.geometry = g;
    return true;
}

/// endregion </Frame geometry>

void Screen::PostVideoModeChanged()
{
    // Skipped during construction (pEmulator not wired yet)
    if (_context && _context->pEmulator)
    {
        MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
        messageCenter.Post(NC_VIDEO_MODE_CHANGED, new EmulatorFramePayload(_context->pEmulator->GetUUID(), 0));
    }
}

void Screen::SetExternalPicture(uint8_t* buffer, uint16_t width, uint16_t height, uint32_t framePeriodUs)
{
    const size_t size = static_cast<size_t>(width) * height * RGBA_SIZE;
    bool changed = false;
    {
        std::unique_lock<std::mutex> lock(_presentMutex);
        changed = !IsExternalPictureActive() || _external.memoryBuffer != buffer || _external.width != width ||
                  _external.height != height;
        if (changed)
        {
            // The slots are made anew: no reader copies one
            WaitSlotUnpinnedLocked(lock, PRESENT_SLOTS);
            changed = !IsExternalPictureActive() || _external.memoryBuffer != buffer || _external.width != width ||
                      _external.height != height;
        }
        _external.videoMode = M_NUL;  // no raster descriptor of the machine: consumers take the whole picture
        _external.width = width;
        _external.height = height;
        _external.memoryBuffer = buffer;
        _external.memoryBufferSize = size;
        _externalFramePeriodUs = framePeriodUs;
        if (changed)
            ResizePresentSlotsLocked(lock, size);
        _externalActive.store(true, std::memory_order_release);
    }
    if (changed)
        PostVideoModeChanged();
}

void Screen::SetExternalSettle(ExternalSettle settle, void* owner)
{
    if (!settle && owner != _externalSettleOwner)
        return;
    _externalSettle = settle;
    _externalSettleOwner = settle ? owner : nullptr;
}

void Screen::SettleExternalFrames()
{
    if (_externalSettle)
        _externalSettle(_externalSettleOwner);
}

void Screen::SetExternalCatchUp(ExternalCatchUp catchUp, void* owner)
{
    if (!catchUp && owner != _externalCatchUpOwner)
        return;
    _externalCatchUp = catchUp;
    _externalCatchUpOwner = catchUp ? owner : nullptr;
}

void Screen::CatchUpExternalPicture()
{
    if (_externalCatchUp && IsExternalPictureActive())
        _externalCatchUp(_externalCatchUpOwner);
}

void Screen::ClearExternalPicture()
{
    if (!IsExternalPictureActive())
        return;
    {
        std::unique_lock<std::mutex> lock(_presentMutex);
        WaitSlotUnpinnedLocked(lock, PRESENT_SLOTS);
        _externalActive.store(false, std::memory_order_release);
        _external = FramebufferDescriptor{};
        ResizePresentSlotsLocked(lock, _framebuffer.memoryBufferSize);
    }
    PostVideoModeChanged();
}

uint8_t Screen::ExternalDelayFrames(uint8_t nativeFrames) const
{
    if (_externalFramePeriodUs == 0)
        return nativeFrames;
    const uint64_t us = static_cast<uint64_t>(nativeFrames) * NativeFramePeriodUs();
    const uint64_t frames = (us + _externalFramePeriodUs / 2) / _externalFramePeriodUs;
    return static_cast<uint8_t>(std::min<uint64_t>(frames, PRESENT_SLOTS - 1));
}

void Screen::LatchExternalFrame()
{
    LatchExternalFrame(nullptr, nullptr);
}

bool Screen::LatchExternalFrame(ExternalFill fill, void* context, const ExternalFrameStamp* stamp)
{
    if (!IsExternalPictureActive() || _external.memoryBuffer == nullptr)
        return false;

    std::unique_lock<std::mutex> lock(_presentMutex);
    while (_presentSlotPins[_presentLatchCounter % PRESENT_SLOTS] != 0)  // a reader copies the slot to be written
        WaitSlotUnpinnedLocked(lock, _presentLatchCounter % PRESENT_SLOTS);
    if (_presentSlots[0] == nullptr || _presentBufferSize != _external.memoryBufferSize)
        return false;
    const size_t index = _presentLatchCounter % PRESENT_SLOTS;
    if (fill)
        fill(context, _presentSlots[index], _presentBufferSize);
    const bool repeated = !fill && LatchPixelsLocked(index, _external.memoryBuffer);
    _presentPlaneB[index].clear();  // plane B belongs to the ZX raster
    _presentSlotWindow[index] = TemporalWindow{};  // no temporal output for an external frame
    _presentSlotGeometry[index] = stamp ? DescribeExternalFrame(stamp->frameNumber) : DescribeExternalFrame();
    _presentSlotSerial[index] = ++_presentSerial;
    _presentSlotProcessed[index] = false;
    _presentSlotQueuedIn[index] = 0;
    LatchedContentLocked(index, repeated);
    _presentSlotShown[index] = false;
    _presentSlotReport[index] = zxdlss::FrameReport{};
    _presentLatchCounter++;
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    ResetSlotTimingLocked(index);
    _presentSlotTiming[index].latchNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    // The card's frame is complete here, inside the machine's frame: its sound ends at this fraction of the frame's
    if (stamp)
        _presentSlotTiming[index].fraction = std::clamp(stamp->fraction, 0.0f, 1.0f);
    else if (_context && _context->pCore && _context->config.frame)
    {
        const double now = static_cast<double>(_context->pCore->GetZ80()->t) / _context->config.frame;
        _presentSlotTiming[index].fraction = static_cast<float>(std::clamp(now, 0.0, 1.0));
    }
    _lastLatchTimestampUs.store(std::chrono::duration_cast<std::chrono::microseconds>(now).count(),
                                std::memory_order_release);
    return true;
}

void Screen::LatchFramebuffer()
{
    // Runs on the emulation thread, which is also the only mutator of
    // _framebuffer - those fields are stable here
    if (_framebuffer.memoryBuffer == nullptr)
        return;
    // The monitor shows an external picture: its owner latches its frames
    if (IsExternalPictureActive())
        return;

    std::unique_lock<std::mutex> lock(_presentMutex);
    while (_presentSlotPins[_presentLatchCounter % PRESENT_SLOTS] != 0)  // a reader copies the slot to be written
        WaitSlotUnpinnedLocked(lock, _presentLatchCounter % PRESENT_SLOTS);
    if (_presentSlots[0] && _presentBufferSize == _framebuffer.memoryBufferSize)
    {
        const size_t index = _presentLatchCounter % PRESENT_SLOTS;
        const bool repeated = LatchPixelsLocked(index, _framebuffer.memoryBuffer);
        // SIMD-CANDIDATE(O-13): 200 KB copy per frame, only while zxdlss is on
        if (_planeBEnabled)
            _presentPlaneB[index].assign(_planeB.begin(), _planeB.end());
        else if (!_presentPlaneB[index].empty())
            _presentPlaneB[index].clear();
        _presentSlotGeometry[index] = DescribeNativeFrame();
        _presentSlotSerial[index] = ++_presentSerial;
        _presentSlotProcessed[index] = false;
        _presentSlotQueuedIn[index] = 0;
        LatchedContentLocked(index, repeated);
        _presentSlotShown[index] = false;
        _presentSlotReport[index] = zxdlss::FrameReport{};
        _presentLatchCounter++;
        ResetSlotTimingLocked(index);
        _presentSlotTiming[index].latchNs =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();

        // Temporal effect: the worker processes this frame and writes an older
        // one back (WriteTemporalOutput takes _presentMutex: Submit must not)
        if (_temporal)
        {
            // The machine's ZX frame (plane B, the colors it is drawn in now, where it sits
            // in the framebuffer); nothing to prepare while no algorithm is selected
            TemporalFrame& frame = _temporalFrame;
            frame.planeB = nullptr;
            frame.width = frame.height = 0;
            frame.window = TemporalWindow{};
            frame.notApplicable.clear();
            if (_temporal->IsEnabled())
                TemporalInput(frame);
            _presentSlotWindow[index] = frame.window;
            uint64_t generation = 0;
            const int delay = _temporal->Submit(_presentSerial, frame.planeB, frame.width, frame.height,
                                                frame.palette, &frame.notApplicable, &generation);
            // Queued: its output is to come (CopyNextFrame waits for it)
            _presentSlotQueuedIn[index] = delay > 0 ? generation : 0;
            _temporalQueued = _temporal.get();
            // Smooth motion reads ahead: when frame N is due it draws towards N + 1, whose output comes a look-ahead
            // after N + 1's latch. With the effect's delay alone that output came only as N was due, less the worker's
            // time; a presenter that draws a picture ahead of its refresh (Metal: ~40 ms) had no next frame for about
            // 85 % of the pictures (starved 798 of 943 on a 60 Hz Mac, 0 on GL that draws at the refresh). One frame
            // more while smooth motion is set: the margin of the frames without the effect (the sound follows)
            const bool readsAhead =
                _context && _context->config.smoothMotion != static_cast<uint8_t>(smoothmotion::Mode::Off);
            const int presentDelay = delay > 0 && readsAhead ? delay + 1 : delay;
            _temporalDelayFrames.store(static_cast<uint8_t>(presentDelay), std::memory_order_release);
        }
        UpdateAudioDelay();

        _lastLatchTimestampUs.store(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count(),
            std::memory_order_release);
    }
}

void Screen::FlushAndPresentFramebuffer()
{
    // What the monitor shows: the external picture (VDAC2's FT812) while one is active
    const bool external = IsExternalPictureActive();
    const FramebufferDescriptor& shown = external ? _external : _framebuffer;
    if (shown.memoryBuffer == nullptr)
        return;

    std::unique_lock<std::mutex> lock(_presentMutex);
    WaitSlotUnpinnedLocked(lock, 0);
    if (_presentSlots[0] == nullptr || _presentBufferSize != shown.memoryBufferSize)
        return;

    // Empty the delay line, then make the freshly rendered frame its only
    // content, due at once: CopyPresentedFramebuffer serves it; once
    // playback resumes the queue refills on its own.
    _presentLatchCounter = 0;
    VideoUtils::CopyFrameBuffer(_presentSlots[0], shown.memoryBuffer, _presentBufferSize);
    if (_planeBEnabled && !external)   // plane B belongs to the ZX raster
        _presentPlaneB[0].assign(_planeB.begin(), _planeB.end());
    else
        _presentPlaneB[0].clear();
    _presentSlotGeometry[0] = external ? DescribeExternalFrame() : DescribeNativeFrame();
    _presentSlotSerial[0] = ++_presentSerial;
    _presentSlotWindow[0] = TemporalWindow{};  // never submitted: the effect restarts below
    _presentSlotProcessed[0] = false;
    _presentSlotQueuedIn[0] = 0;
    NewSlotContentLocked(0);
    _presentSlotShown[0] = false;
    _presentSlotReport[0] = zxdlss::FrameReport{};
    _presentLatchCounter = 1;
    // Shown at once: the sequence broke, the frame clock starts over with the next frame
    ResetSlotTimingLocked(0);
    {
        const int64_t now =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        _presentSlotTiming[0].latchNs = now;
        _presentSlotTiming[0].targetNs = now;
        _presentSlotTiming[0].timed = true;
        _presentSlotTiming[0].source = FrameClockSource::Latch;
    }
    _frameClockResetPending.store(true, std::memory_order_release);

    // The frame sequence broke: the temporal effect restarts, this frame shows raw
    if (_temporal)
        _temporal->Reset();

    _lastLatchTimestampUs.store(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count(),
        std::memory_order_release);
}

/// region <Frames by time>

void Screen::ResetSlotTimingLocked(size_t index)
{
    _presentSlotTiming[index] = PresentSlotTiming{};
}

void Screen::StampPresentTiming(const FrameStampInput& in)
{
    // The audio clock, when this instance's sound reaches a device
    const AudioDeviceDescriptor* device =
        _context ? _context->pAudioDeviceDescriptor.load(std::memory_order_acquire) : nullptr;
    const int64_t offsetNs = _context ? static_cast<int64_t>(_context->config.lipSyncOffsetMs) * 1'000'000 : 0;
    const int64_t period = in.periodNs > 0 ? in.periodNs : static_cast<int64_t>(NativeFramePeriodUs()) * 1000;

    std::lock_guard<std::mutex> lock(_presentMutex);
    _stampingActive = true;
    if (_frameClockResetPending.exchange(false, std::memory_order_acq_rel))
    {
        _frameClock.Reset();
        _haveLastStamp = false;
    }

    // Where the last frame end was: the start of this frame's sound and time
    const bool prevAudio = _haveLastStamp && _lastStampHadAudio && in.haveAudio;
    const uint64_t audioBegin =
        prevAudio ? _lastStampAudioEnd
                  : in.audioEndStreamFrame - std::min<uint64_t>(in.audioEndStreamFrame, in.audioFramesPerFrame);
    const bool prevEmulated = _haveLastStamp && _lastStampHadEmulated && in.haveEmulated;
    const int64_t emulatedBegin = prevEmulated ? _lastStampEmulatedEnd : in.emulatedEndNs - period;

    // The video delay without the audio clock: one frame, or the temporal effect's look-ahead. A run not paced to
    // real time (turbo, stepping) has no sound to wait for: the look-ahead only. Low-latency video waits for neither
    // clock: a frame is due at its latch (plus the look-ahead)
    const bool lowLatency = _lowLatency.load(std::memory_order_acquire);
    const int64_t temporal = _temporalDelayFrames.load(std::memory_order_acquire);
    const int64_t emulatedDelay = (temporal > 1 ? temporal : 1) * period;
    const int64_t latchDelay = temporal * period;
    // The effect switched on or off (or another look-ahead): the delay steps by its look-ahead, the sound with it at
    // the same latch (UpdateAudioDelay). Cut to the new time at once: carried, the step (up to 7 frames) was paid back
    // over seconds, the frames due before their output could come (smooth motion starved for ~3 s, the picture
    // ahead of its sound meanwhile)
    bool delayChanged = _haveLastStamp && temporal != _lastStampTemporal;

    // The untimed frames latched since the last stamp, oldest first (one per machine frame; an external picture
    // at its own rate may give none or several)
    size_t indices[PRESENT_SLOTS];
    const size_t count = EligibleSlotsLocked(indices);
    for (size_t k = 0; k < count; k++)
    {
        const size_t i = indices[k];
        PresentSlotTiming& timing = _presentSlotTiming[i];
        if (timing.timed || _presentSlotSerial[i] <= _lastStampedSerial)
            continue;
        const double f = timing.fraction;
        const bool external = _presentSlotGeometry[i].source == FrameSource::External;

        FrameTimingInput input;
        input.latchNs = timing.latchNs;
        input.periodNs = external && _externalFramePeriodUs ? static_cast<int64_t>(_externalFramePeriodUs) * 1000
                                                            : period;
        input.offsetNs = offsetNs;
        input.emulatedDelayNs = emulatedDelay;
        input.latchDelayNs = latchDelay;
        input.maxDelayNs = static_cast<int64_t>(kMaxVideoDelayFrames) * input.periodNs;
        input.cut = delayChanged;
        delayChanged = false;
        _lastStampTemporal = temporal;
        if (in.haveAudio && device && !lowLatency)
        {
            const uint64_t streamFrame =
                audioBegin + static_cast<uint64_t>(f * static_cast<double>(in.audioEndStreamFrame - audioBegin));
            int64_t heard = 0;
            if (device->clock.TimeOfStreamFrame(streamFrame, in.nowNs, &heard))
            {
                input.haveAudio = true;
                input.audioNs = heard;
            }
        }
        if (in.haveEmulated && !lowLatency)
        {
            input.haveEmulated = true;
            input.emulatedNs = emulatedBegin + static_cast<int64_t>(f * static_cast<double>(in.emulatedEndNs - emulatedBegin));
        }

        const FrameTimingResult result = _frameClock.Next(input);
        timing.targetNs = result.targetNs;
        timing.source = result.source;
        timing.periodNs = input.periodNs;
        timing.timed = true;
        _lastStampedSerial = _presentSlotSerial[i];
    }

    _haveLastStamp = true;
    _lastStampHadAudio = in.haveAudio;
    _lastStampAudioEnd = in.audioEndStreamFrame;
    _lastStampHadEmulated = in.haveEmulated;
    _lastStampEmulatedEnd = in.emulatedEndNs;
}

size_t Screen::EligibleSlotsLocked(size_t* indices) const
{
    if (_presentSlots[0] == nullptr || _presentBufferSize == 0 || _presentLatchCounter == 0)
        return 0;
    const uint64_t held = std::min<uint64_t>(_presentLatchCounter, PRESENT_SLOTS);
    size_t count = 0;
    for (uint64_t k = held; k > 0; k--)
    {
        const size_t index = static_cast<size_t>((_presentLatchCounter - k) % PRESENT_SLOTS);
        const PictureGeometry& g = _presentSlotGeometry[index];
        if (_presentSlotSerial[index] == 0 || g.width == 0 || g.height == 0 ||
            static_cast<size_t>(g.stride) * g.height != _presentBufferSize)
            continue;
        indices[count++] = index;
    }
    return count;
}

int64_t Screen::SlotTargetLocked(size_t index) const
{
    const PresentSlotTiming& timing = _presentSlotTiming[index];
    if (timing.timed)
        return timing.targetNs;
    // No frame clock runs for this screen (no MainLoop): the latch time is the best there is. With one running, an
    // untimed frame waits for its stamp
    return _stampingActive ? INT64_MAX : timing.latchNs;
}

void Screen::NewSlotContentLocked(size_t index)
{
    // Unique across screens: a window that switches to another instance's screen never takes its frame for its own
    static std::atomic<uint64_t> nextContent{0};
    _presentSlotContent[index] = nextContent.fetch_add(1, std::memory_order_relaxed) + 1;
}

bool Screen::LatchPixelsLocked(size_t index, const uint8_t* pixels)
{
    // The slot latched before holds the bytes of its version (every write into a slot makes a new one): equal bytes
    // here are that version's picture. A slot cleared or reallocated since holds its own version too, so any slot
    // compares truthfully; the one before is the frame a static picture repeats
    const size_t before = (index + PRESENT_SLOTS - 1) % PRESENT_SLOTS;
    if (_presentSlots[before] == nullptr || _presentSlotContent[before] == 0)
    {
        VideoUtils::CopyFrameBuffer(_presentSlots[index], pixels, _presentBufferSize);
        return false;
    }
    return VideoUtils::CopyFrameBufferCompare(_presentSlots[index], pixels, _presentSlots[before], _presentBufferSize);
}

void Screen::LatchedContentLocked(size_t index, bool repeated)
{
    if (!repeated)
    {
        NewSlotContentLocked(index);
        return;
    }
    _presentSlotContent[index] = _presentSlotContent[(index + PRESENT_SLOTS - 1) % PRESENT_SLOTS];
}

bool Screen::SlotAwaitsOutputLocked(size_t index) const
{
    return _presentSlotQueuedIn[index] != 0 && !_presentSlotProcessed[index] && _temporalQueued &&
           _temporalQueued->Generation() == _presentSlotQueuedIn[index];
}

void Screen::MarkServedLocked(size_t index) const
{
    _presentSlotShown[index] = true;
    // The effect's readout (processed or raw on screen, the frame's report: the dialog's LED) is of the frame a
    // window shows. A screenshot, a capture or the shared-memory export served another frame leaves it, unless no
    // window's frame is held any more (nothing shows the frames: the last served one tells)
    if (_shownSerial != 0)
        for (size_t i = 0; i < PRESENT_SLOTS; i++)
            if (i != index && _presentSlotSerial[i] == _shownSerial)
                return;
    _showingProcessed.store(_presentSlotProcessed[index], std::memory_order_relaxed);
    _shownReport = _presentSlotReport[index];
}

void Screen::MarkShownLocked(size_t index) const
{
    _presentSlotShown[index] = true;
    _showingProcessed.store(_presentSlotProcessed[index], std::memory_order_relaxed);
    _shownReport = _presentSlotReport[index];
    _shownSerial = _presentSlotSerial[index];
    const PresentSlotTiming& timing = _presentSlotTiming[index];
    const int64_t target = timing.timed ? timing.targetNs : timing.latchNs;
    _shownDelayNs = target > timing.latchNs ? target - timing.latchNs : 0;
}

bool Screen::ChooseSlotLocked(int64_t hostNs, size_t* chosen, size_t* next, bool* early) const
{
    size_t indices[PRESENT_SLOTS];
    size_t count = EligibleSlotsLocked(indices);
    if (count == 0)
        return false;
    // A temporal effect writes its output into a frame once its look-ahead has arrived: the newest frames are not
    // served before (a stopped machine's frames are all due, SettlePresentTiming). An external picture has none
    const size_t temporal = _temporalDelayFrames.load(std::memory_order_acquire);
    if (temporal > 0 && !IsExternalPictureActive())
    {
        const size_t held = count;
        count = count > temporal ? count - temporal : 1;
        // Never back past the frame a window shows: an effect switched on mid-stream (its look-ahead longer than the
        // delay so far) holds that frame until its look-ahead has passed the frames after it, the picture does not
        // jump back to frames already shown
        if (_shownSerial != 0)
            for (size_t k = count; k < held; k++)
                if (_presentSlotSerial[indices[k]] == _shownSerial)
                {
                    count = k + 1;
                    break;
                }
    }

    // Oldest first: the newest frame due by hostNs, and the first one after it
    *chosen = PRESENT_SLOTS;
    *next = PRESENT_SLOTS;
    size_t oldest = PRESENT_SLOTS;
    for (size_t k = 0; k < count; k++)
    {
        const int64_t target = SlotTargetLocked(indices[k]);
        if (target == INT64_MAX)
            continue;
        if (oldest == PRESENT_SLOTS)
            oldest = indices[k];
        if (target <= hostNs)
        {
            *chosen = indices[k];
            *next = PRESENT_SLOTS;
        }
        else if (*next == PRESENT_SLOTS)
        {
            *next = indices[k];
        }
    }
    *early = *chosen == PRESENT_SLOTS;
    if (*early)
    {
        // Every frame's target is later (start up): the oldest; nothing timed yet (the first frame's sound not
        // delivered): the oldest latched
        *chosen = oldest != PRESENT_SLOTS ? oldest : indices[0];
        *next = PRESENT_SLOTS;
    }
    return true;
}

void Screen::WaitSlotUnpinnedLocked(std::unique_lock<std::mutex>& lock, size_t index)
{
    const auto unpinned = [this, index] {
        if (index < PRESENT_SLOTS)
            return _presentSlotPins[index] == 0;
        for (uint32_t pins : _presentSlotPins)
            if (pins != 0)
                return false;
        return true;
    };
    if (unpinned())
        return;
    _presentPinWaiters++;
    _presentSlotUnpinned.wait(lock, unpinned);
    _presentPinWaiters--;
}

void Screen::UnpinSlots(size_t first, size_t second)
{
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(_presentMutex);
        for (size_t index : {first, second})
            if (index < PRESENT_SLOTS && --_presentSlotPins[index] == 0 && _presentPinWaiters > 0)
                wake = true;
    }
    if (wake)
        _presentSlotUnpinned.notify_all();
}

bool Screen::CopyFrameAt(int64_t hostNs, uint8_t* dst, size_t dstSize, PresentFrameInfo* info, uint8_t* nextDst)
{
    if (dst == nullptr)
        return false;
    size_t chosen = PRESENT_SLOTS;
    size_t next = PRESENT_SLOTS;
    const uint8_t* source = nullptr;
    const uint8_t* nextSource = nullptr;
    size_t size = 0;
    const uint64_t held = info ? info->content : 0;  // the version dst holds
    {
        std::lock_guard<std::mutex> lock(_presentMutex);
        if (dstSize < _presentBufferSize)
            return false;
        bool early = false;
        if (!ChooseSlotLocked(hostNs, &chosen, &next, &early) || SlotTargetLocked(chosen) == INT64_MAX)
            return false;
        MarkShownLocked(chosen);
        const bool copy = held == 0 || held != _presentSlotContent[chosen];
        _earlyServed += early ? 1 : 0;
        if (info)
        {
            *info = PresentFrameInfo{};
            info->serial = _presentSlotSerial[chosen];
            info->targetNs = SlotTargetLocked(chosen);
            info->latchNs = _presentSlotTiming[chosen].latchNs;
            info->source = _presentSlotTiming[chosen].source;
            info->periodNs = _presentSlotTiming[chosen].periodNs;
            info->geometry = _presentSlotGeometry[chosen];
            info->early = early;
            info->atOnce = _lowLatency.load(std::memory_order_acquire);
            info->content = _presentSlotContent[chosen];
            info->copied = copy;
            if (next != PRESENT_SLOTS)
            {
                info->nextSerial = _presentSlotSerial[next];
                info->nextTargetNs = SlotTargetLocked(next);
                const int64_t span = info->nextTargetNs - info->targetNs;
                if (span > 0)
                    info->blend = static_cast<float>(std::clamp(
                        static_cast<double>(hostNs - info->targetNs) / static_cast<double>(span), 0.0, 1.0));
            }
        }
        if (!nextDst)
            next = PRESENT_SLOTS;
        // Pinned: copied below, outside the lock; their writers wait for the copy (WaitSlotUnpinnedLocked). The
        // version the caller holds already: neither copied nor pinned (a refresh between two frames)
        if (copy)
        {
            _presentSlotPins[chosen]++;
            source = _presentSlots[chosen];
        }
        else
            chosen = PRESENT_SLOTS;
        if (next != PRESENT_SLOTS)
        {
            _presentSlotPins[next]++;
            nextSource = _presentSlots[next];
        }
        size = _presentBufferSize;
    }
    if (source)
        VideoUtils::CopyFrameBuffer(dst, source, size);
    if (nextSource)
        VideoUtils::CopyFrameBuffer(nextDst, nextSource, size);
    if (chosen != PRESENT_SLOTS || next != PRESENT_SLOTS)
        UnpinSlots(chosen, next);
    return true;
}

bool Screen::CopyNextFrame(uint64_t afterSerial, uint8_t* dst, size_t dstSize, PresentFrameInfo* info, bool markShown)
{
    if (dst == nullptr)
        return false;
    size_t found = PRESENT_SLOTS;
    const uint8_t* source = nullptr;
    size_t size = 0;
    {
        std::lock_guard<std::mutex> lock(_presentMutex);
        if (dstSize < _presentBufferSize)
            return false;
        size_t indices[PRESENT_SLOTS];
        const size_t count = EligibleSlotsLocked(indices);
        // A temporal effect's newest frames are not written yet: each frame waits for its own output, not for the
        // effect's whole delay (look-ahead + 1 for the worker). Cut by the delay, the read ahead got a frame one latch
        // after its output was in, and the frame after the one due came only as that one was due: smooth motion had
        // no next frame to go towards for about half the frames (starved) with ZX DLSS on
        const size_t temporal = _temporalDelayFrames.load(std::memory_order_acquire);
        for (size_t k = 0; k < count; k++)
        {
            const size_t index = indices[k];
            if (_presentSlotSerial[index] > afterSerial && SlotTargetLocked(index) != INT64_MAX)
            {
                // Its output still to come (the worker behind by a frame or two): waited for. Handed out raw, the
                // reader would keep the flicker for good (it takes each frame once)
                if (temporal > 0 && SlotAwaitsOutputLocked(index))
                    return false;
                found = index;
                break;
            }
        }
        if (found == PRESENT_SLOTS)
            return false;
        if (markShown)
            MarkShownLocked(found);
        if (info)
        {
            *info = PresentFrameInfo{};
            info->serial = _presentSlotSerial[found];
            info->targetNs = SlotTargetLocked(found);
            info->latchNs = _presentSlotTiming[found].latchNs;
            info->source = _presentSlotTiming[found].source;
            info->periodNs = _presentSlotTiming[found].periodNs;
            info->geometry = _presentSlotGeometry[found];
            info->atOnce = _lowLatency.load(std::memory_order_acquire);
            info->content = _presentSlotContent[found];
            info->copied = true;
        }
        _presentSlotPins[found]++;  // copied outside the lock (CopyFrameAt)
        source = _presentSlots[found];
        size = _presentBufferSize;
    }
    VideoUtils::CopyFrameBuffer(dst, source, size);
    UnpinSlots(found, PRESENT_SLOTS);
    return true;
}

void Screen::SettlePresentTiming()
{
    const int64_t now =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard<std::mutex> lock(_presentMutex);
    for (size_t i = 0; i < PRESENT_SLOTS; i++)
    {
        PresentSlotTiming& timing = _presentSlotTiming[i];
        if (_presentSlotSerial[i] == 0)
            continue;
        // A frame whose sound was not delivered yet (the stop came between its latch and its stamp) is due as well
        if (!timing.timed || timing.targetNs > now)
        {
            timing.targetNs = std::min(timing.timed ? timing.targetNs : now, now);
            timing.timed = true;
            if (timing.source == FrameClockSource::None)
                timing.source = FrameClockSource::Latch;
        }
    }
    _lastStampedSerial = _presentSerial;
    _frameClockResetPending.store(true, std::memory_order_release);
}

uint32_t Screen::GetPresentDelayUs()
{
    {
        std::lock_guard<std::mutex> lock(_presentMutex);
        if (_shownSerial != 0)
            return static_cast<uint32_t>(std::min<int64_t>(_shownDelayNs / 1000, UINT32_MAX));
    }
    const uint64_t period = IsExternalPictureActive() && _externalFramePeriodUs ? _externalFramePeriodUs
                                                                                : NativeFramePeriodUs();
    return static_cast<uint32_t>(GetEffectivePresentDelayFrames() * period);
}

uint32_t Screen::GetShownDelayFrames()
{
    std::lock_guard<std::mutex> lock(_presentMutex);
    return _shownSerial != 0 && _presentSerial > _shownSerial ? static_cast<uint32_t>(_presentSerial - _shownSerial)
                                                              : 0;
}

PresentTimingStats Screen::GetPresentTimingStats()
{
    std::lock_guard<std::mutex> lock(_presentMutex);
    const FrameClock::Stats& clock = _frameClock.GetStats();
    PresentTimingStats out;
    out.source = clock.source;
    out.carried = clock.carried;
    out.cuts = clock.cuts;
    out.carryNs = clock.carryNs;
    out.delayClamped = clock.lastClamped;
    out.clampedFrames = clock.clamped;
    out.early = _earlyServed;
    // At the period of the frame timed last
    int64_t period = 0;
    for (size_t i = 0; i < PRESENT_SLOTS; i++)
        if (_presentSlotSerial[i] == _lastStampedSerial && _presentSlotTiming[i].timed)
            period = _presentSlotTiming[i].periodNs;
    if (period <= 0)
        period = static_cast<int64_t>(NativeFramePeriodUs()) * 1000;
    out.maxDelayNs = static_cast<int64_t>(kMaxVideoDelayFrames) * period;
    return out;
}

/// endregion </Frames by time>

bool Screen::CopyPresentedFramebuffer(uint8_t* dst, size_t dstSize)
{
    return CopyPresentedFramebuffer(dst, dstSize, nullptr);
}

bool Screen::CopyPresentedFramebuffer(uint8_t* dst, size_t dstSize, PictureGeometry* geometry)
{
    if (dst == nullptr)
        return false;

    // Size check and copy length must both use _presentBufferSize under the
    // mutex: _framebuffer.memoryBufferSize is published outside the lock
    // during mode-switch reallocation, and trusting it here could overread
    // a present buffer from the previous video mode
    size_t index = 0;
    const uint8_t* slot = nullptr;
    size_t size = 0;
    {
        std::lock_guard<std::mutex> lock(_presentMutex);
        if (_presentRingOff)
        {
            // No ring (SetPresentRing): the frame as drawn
            FrameSnapshot frame;
            if (!CaptureCurrentFrame(frame) || dstSize < frame.pixels.size())
                return false;
            std::memcpy(dst, frame.pixels.data(), frame.pixels.size());
            if (geometry != nullptr)
                *geometry = frame.geometry;
            return true;
        }
        if (dstSize < _presentBufferSize)
            return false;
        slot = PresentedSlotLocked(&index);
        if (!slot)
            return false;
        if (geometry != nullptr)
            *geometry = _presentSlotGeometry[index];
        _presentSlotPins[index]++;  // copied outside the lock (CopyFrameAt)
        size = _presentBufferSize;
    }
    VideoUtils::CopyFrameBuffer(dst, slot, size);
    UnpinSlots(index, PRESENT_SLOTS);
    return true;
}

/// The present slot readers are served; caller holds _presentMutex.
/// @param index receives the slot index (for the matching plane B)
const uint8_t* Screen::PresentedSlotLocked(size_t* index) const
{
    if (_presentSlots[0] == nullptr || _presentBufferSize == 0)
        return nullptr;
    if (_presentLatchCounter == 0)
    {
        // Nothing latched yet: serve the zeroed slot (black frame) - callers
        // treat a false return as "no present buffer", not "not yet"
        if (index)
            *index = 0;
        return _presentSlots[0];
    }

    // A/V sync: the frame whose sound is heard now (CopyFrameAt)
    const int64_t now =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    size_t chosen = PRESENT_SLOTS;
    size_t next = PRESENT_SLOTS;
    bool early = false;
    // No slot holds a whole frame of this buffer's size (a mode switch is under way): the newest latched
    if (!ChooseSlotLocked(now, &chosen, &next, &early))
        chosen = static_cast<size_t>((_presentLatchCounter - 1) % PRESENT_SLOTS);
    if (index)
        *index = chosen;
    // A screenshot or a capture: the temporal effect's marks, not the window's shown frame
    MarkServedLocked(chosen);
    return _presentSlots[chosen];
}

bool Screen::SetTemporalAlgorithm(const std::string& name)
{
    {
        std::lock_guard<std::mutex> lock(_temporalCreateMutex);
        if (!_temporal)
        {
            if (name.empty())
                return true;
            _temporal = std::make_unique<TemporalEffects>(
                [this](uint64_t serial, const uint8_t* rgb, int width, int height,
                       const zxdlss::FrameReport& report) {
                    if (_temporalWriteGate)
                        _temporalWriteGate(serial);
                    return WriteTemporalOutput(serial, rgb, width, height, report);
                });
        }
    }
    const bool wasOn = !_temporal->GetAlgorithm().empty();
    if (!_temporal->SetAlgorithm(name))
        return false;

    // The algorithm reads plane B, which only the per-T renderer writes: switch
    // zxdlss and screenhq on with it, and back to what they were when it goes off
    FeatureManager* features = _context ? _context->pFeatureManager : nullptr;
    if (features && !name.empty() && !wasOn)
    {
        _temporalRestoreScreenHQ = !features->isEnabled(Features::kScreenHQ);
        _temporalRestoreZXDLSS = !features->isEnabled(Features::kZXDLSS);
        features->setFeature(Features::kScreenHQ, true);
        features->setFeature(Features::kZXDLSS, true);
    }
    if (name.empty())
    {
        _temporalDelayFrames.store(0, std::memory_order_release);
        if (features && wasOn)
        {
            if (_temporalRestoreZXDLSS)
                features->setFeature(Features::kZXDLSS, false);
            if (_temporalRestoreScreenHQ)
                features->setFeature(Features::kScreenHQ, false);
        }
        _temporalRestoreScreenHQ = _temporalRestoreZXDLSS = false;
    }
    NotifyReadoutsChanged(_context, "video.temporal");
    return true;
}

std::string Screen::GetTemporalAlgorithm()
{
    std::lock_guard<std::mutex> lock(_temporalCreateMutex);
    return _temporal ? _temporal->GetAlgorithm() : std::string();
}

TemporalEffects::Stats Screen::GetTemporalStats()
{
    std::lock_guard<std::mutex> lock(_temporalCreateMutex);
    TemporalEffects::Stats stats = _temporal ? _temporal->GetStats() : TemporalEffects::Stats{};
    stats.showingProcessed = stats.active && _showingProcessed.load(std::memory_order_relaxed);
    if (stats.showingProcessed)
    {
        std::lock_guard<std::mutex> lock(_presentMutex);
        stats.shownFrame = _shownReport;
    }
    stats.correcting = stats.showingProcessed && zxdlss::corrected(stats.shownFrame);
    return stats;
}

/// Worker thread: the algorithm's output (RGB8) for the frame latched with
/// `serial`, written over that frame's present slot (RGBA8888, alpha opaque)
TemporalEffects::WriteResult Screen::WriteTemporalOutput(uint64_t serial, const uint8_t* rgb, int width, int height,
                                                        const zxdlss::FrameReport& report)
{
    using Result = TemporalEffects::WriteResult;
    std::unique_lock<std::mutex> lock(_presentMutex);
    const int fbWidth = static_cast<int>(_framebuffer.width);
    const int fbHeight = static_cast<int>(_framebuffer.height);
    if (_presentSlots[0] == nullptr || _presentBufferSize != static_cast<size_t>(fbWidth) * fbHeight * RGBA_SIZE)
        return Result::Gone;
    for (size_t i = 0; i < PRESENT_SLOTS; i++)
    {
        if (_presentSlotSerial[i] != serial)
            continue;
        if (_presentSlotPins[i] != 0)
        {
            // A reader copies the frame: it gets it raw; the output goes in once the copy is done (the slot may hold
            // another frame by then: look again)
            WaitSlotUnpinnedLocked(lock, i);
            if (_presentSlots[0] == nullptr ||
                _presentBufferSize != static_cast<size_t>(fbWidth) * fbHeight * RGBA_SIZE)
                return Result::Gone;
            i = static_cast<size_t>(-1);
            continue;
        }
        // The ZX frame's place in this slot's framebuffer (recorded at its latch)
        const TemporalWindow& w = _presentSlotWindow[i];
        if (w.width != width || w.height != height || w.scaleX < 1 || w.x0 < 0 || w.y0 < 0 ||
            w.x0 + width * w.scaleX > fbWidth || w.y0 + height > fbHeight)
        {
            _presentSlotQueuedIn[i] = 0;  // no output for it: the readers stop waiting
            return Result::Gone;
        }
        // Framebuffer format: RGBA8888 (LE uint32 0xAABBGGRR), byte order R, G, B, A
        uint8_t* const slot = _presentSlots[i];
        if (w.scaleX == 1 && w.x0 == 0 && width == fbWidth)
        {
            // A ZX raster: the output is the frame
            uint8_t* dst = slot + static_cast<size_t>(w.y0) * fbWidth * RGBA_SIZE;
            const size_t pixels = static_cast<size_t>(width) * height;
            for (size_t p = 0; p < pixels; ++p)  // SIMD-CANDIDATE(O-14): RGB8 -> RGBA8888 expand
            {
                dst[p * 4 + 0] = rgb[p * 3 + 0];
                dst[p * 4 + 1] = rgb[p * 3 + 1];
                dst[p * 4 + 2] = rgb[p * 3 + 2];
                dst[p * 4 + 3] = 0xFF;
            }
        }
        else
        {
            // A ZX frame inside a wider picture (the Sprinter's Spectrum mode): every ZX pixel
            // scaleX framebuffer pixels; the columns left and right of the window are border,
            // they repeat the frame's edge pixel so the border stays one color
            auto rgba = [](const uint8_t* p) {
                return 0xFF000000u | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[1]) << 8) | p[0];
            };
            for (int y = 0; y < height; ++y)
            {
                uint32_t* row = reinterpret_cast<uint32_t*>(slot) + static_cast<size_t>(w.y0 + y) * fbWidth;
                const uint8_t* src = rgb + static_cast<size_t>(y) * width * 3;
                const uint32_t left = rgba(src);
                const uint32_t right = rgba(src + static_cast<size_t>(width - 1) * 3);
                int x = 0;
                for (; x < w.x0; ++x)
                    row[x] = left;
                for (int zx = 0; zx < width; ++zx)
                {
                    const uint32_t c = rgba(src + static_cast<size_t>(zx) * 3);
                    for (int k = 0; k < w.scaleX; ++k)
                        row[x++] = c;
                }
                for (; x < fbWidth; ++x)
                    row[x] = right;
            }
        }
        _presentSlotProcessed[i] = true;
        NewSlotContentLocked(i);
        _presentSlotReport[i] = report;
        // Already shown raw: a reader got the frame before its output arrived
        return _presentSlotShown[i] ? Result::WrittenAfterShown : Result::Written;
    }
    return Result::Gone;
}

void Screen::TemporalInput(TemporalFrame& frame)
{
    // A ZX raster: plane B is the ZX frame, and the frame is the whole framebuffer
    frame.planeB = (_planeBEnabled && !_planeB.empty()) ? _planeB.data() : nullptr;
    frame.width = static_cast<int>(_framebuffer.width);
    frame.height = static_cast<int>(_framebuffer.height);
    // The colors the frame is drawn in now: the live palette, not a copy
    GetRGBAPalette16(frame.palette);
    frame.window = TemporalWindow{0, 0, 1, frame.width, frame.height};
}

/// Emulation thread: the audio waits as long as the video beyond the configured
/// A/V delay (the temporal effect's look-ahead), so picture and sound stay in sync
void Screen::UpdateAudioDelay()
{
    const int base = IsExternalPictureActive() ? ExternalDelayFrames(kAudioPathDelayFrames) : kAudioPathDelayFrames;
    const int effective = GetEffectivePresentDelayFrames();
    const int extra = effective > base ? effective - base : 0;
    if (extra == _audioExtraDelayFrames || !_context || !_context->pSoundManager)
        return;
    _audioExtraDelayFrames = extra;
    _context->pSoundManager->setOutputDelayFrames(extra);
}

FramebufferDescriptor& Screen::GetFramebufferDescriptor()
{
    return IsExternalPictureActive() ? _external : _framebuffer;
}

void Screen::GetFramebufferData(uint32_t** buffer, size_t* size)
{
    const FramebufferDescriptor& shown = GetFramebufferDescriptor();
    if (buffer && size && shown.memoryBuffer && shown.memoryBufferSize)
    {
        *buffer = (uint32_t*)shown.memoryBuffer;
        *size = shown.memoryBufferSize;
    }
}

void Screen::GetRGBAPalette16(uint32_t* colors)
{
    // The 16 ZX colors exactly as the renderer draws them: the first 16 entries of
    // the live palette, in the framebuffer format (RGBA8888, LE uint32 0xAABBGGRR).
    // A separate table here once had R and B swapped, so every ZX-Poly composed
    // picture showed red as blue and blue as red
    if (colors)
    {
        memcpy(colors, _vid.clut, 16 * sizeof(uint32_t));
    }
}

/// endregion </Framebuffer related>

/// region <Display viewport>

void Screen::SetDisplayViewport(const DisplayViewport& viewport)
{
    const bool changed = viewport.cropLeft != _displayViewport.cropLeft ||
                         viewport.cropRight != _displayViewport.cropRight ||
                         viewport.cropTop != _displayViewport.cropTop ||
                         viewport.cropBottom != _displayViewport.cropBottom;
    _displayViewport = viewport;
    // A front end crops its own picture: it follows a change made elsewhere (the WebAPI, a catalogue action)
    if (changed && _context && _context->pEmulator)
    {
        MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
        messageCenter.Post(NC_VIDEO_VIEWPORT_CHANGED, new EmulatorFramePayload(_context->pEmulator->GetUUID(), 0));
    }
}

const DisplayViewport& Screen::GetDisplayViewport() const
{
    return _displayViewport;
}

uint16_t Screen::GetDisplayWidth() const
{
    return _displayViewport.GetDisplayWidth(_framebuffer.width);
}

uint16_t Screen::GetDisplayHeight() const
{
    return _displayViewport.GetDisplayHeight(_framebuffer.height);
}

DisplayGeometry::Size Screen::GetDisplayGeometry() const
{
    return DisplayGeometry::Compute(GetDisplayWidth(), GetDisplayHeight());
}

/// endregion </Display viewport>

uint16_t Screen::FirstStoredRasterLine() const
{
    const RasterDescriptor& timing = GetTimingDescriptor(_mode);
    return static_cast<uint16_t>(timing.vSyncLines + timing.vBlankLines);
}

const RasterDescriptor& Screen::GetTimingDescriptor(VideoModeEnum mode) const
{
    const bool atm3AlcoTiming = (mode == M_P16 || mode == M_PMC) &&
                                _context != nullptr && _context->config.mem_model == MM_ATM3;
    if (mode == M_P384)
        return rasterDescriptors[M_PENTAGON128K];
    if (mode == M_NEXT)
    {
        // the beam runs the frame family NR #03 chose (EmulatorState::ula_timing_class): 1 = 48K, 4 = Pentagon, else 128K
        const uint8_t family = _state ? _state->ula_timing_class : 2;
        if (_state && _state->ula_sixty_hz && family != 4)
        {
            // 60 Hz (zxula_timing.vhd): 264 lines, 8 blank (vc 0-7) + the 256 of the Next's grid; the paper at line 40 is 32 lines into
            // the grid. The frame starts at vc 0, so the grid's first line is the first after the blank ones
            static const RasterDescriptor sixty48 = {352, 256, 256, 192, 48, 32, 448, 64, 32, 4, 4};
            static const RasterDescriptor sixty128 = {352, 256, 256, 192, 48, 32, 456, 64, 32, 4, 4};
            return family == 1 ? sixty48 : sixty128;
        }
        return rasterDescriptors[family == 1 ? M_ZX48 : (family == 4 ? M_PENTAGON128K : M_ZX128)];
    }

    // ATM Turbo 2 v4.50: 308-line raster, the 4 missing lines are vertical blank before the
    // visible area (frame and window placement unchanged). Inferred from the system ROM's
    // frame-timing protection: docs/inprogress/2026-10-01-atm450/frame-timing-protection.md
    if (_context != nullptr && _context->config.mem_model == MM_ATM450 && mode != M_NUL)
    {
        _atm450Timing = rasterDescriptors[mode];
        _atm450Timing.vBlankLines =
            static_cast<uint16_t>(_atm450Timing.vBlankLines - AtmGeometry::kAtm450DroppedBlankLines);
        return _atm450Timing;
    }

    return atm3AlcoTiming ? rasterDescriptors[M_ZX48] : rasterDescriptors[mode];
}

BeamPosition Screen::DescribeBeam(uint32_t tInFrame) const
{
    BeamPosition b;
    const RasterState& rs = _rasterState;
    if (rs.tstatesPerLine == 0)
        return b;

    const RasterDescriptor& rd = GetTimingDescriptor(_mode);
    b.valid = true;
    b.tInFrame = tInFrame;
    b.line = tInFrame / rs.tstatesPerLine;
    b.tInLine = tInFrame % rs.tstatesPerLine;
    b.beamX = b.tInLine * rs.pixelsPerTState;

    if (tInFrame <= rs.blankAreaEnd)
        b.verticalZone = (b.line < rd.vSyncLines) ? "vsync" : "vblank";
    else if (tInFrame <= rs.topBorderAreaEnd)
        b.verticalZone = "top_border";
    else if (tInFrame <= rs.screenAreaEnd)
        b.verticalZone = "screen";
    else if (tInFrame <= rs.bottomBorderAreaEnd)
        b.verticalZone = "bottom_border";

    const bool screenRows = std::strcmp(b.verticalZone, "screen") == 0;
    if (screenRows)
    {
        if (b.tInLine <= rs.leftBorderAreaEnd)
            b.horizontalZone = "left_border";
        else if (b.tInLine <= rs.screenLineAreaEnd)
            b.horizontalZone = "paper";
        else if (b.tInLine <= rs.rightBorderAreaEnd)
            b.horizontalZone = "right_border";
        else
            b.horizontalZone = "hblank";
    }

    b.inPaper = screenRows && std::strcmp(b.horizontalZone, "paper") == 0;
    b.zone = !screenRows ? b.verticalZone : (b.inPaper ? "paper" : (std::strcmp(b.horizontalZone, "hblank") == 0 ? "hblank" : "border"));
    b.inVisibleArea = screenRows && std::strcmp(b.horizontalZone, "hblank") != 0;

    if (b.inPaper)
    {
        b.paperX = (b.tInLine - rs.screenLineAreaStart) * rs.paperDotsPerT;
        b.paperXEnd = b.paperX + rs.paperDotsPerT - 1;
        b.paperY = (tInFrame - rs.screenAreaStart) / rs.tstatesPerLine;
    }
    return b;
}

LineGeometry Screen::GetLineGeometry(VideoModeEnum mode, const RasterDescriptor& timing)
{
    switch (mode)
    {
        // ATM window: 16T of beam border each side of the ZX paper, no side
        // border in the framebuffer (ScreenAtm constants are the source)
        case M_ATM16:
        case M_ATMHR:
        case M_ATMTX:
        case M_ATMTL:
            // Rows with side borders (Pentagon 2.666 LE): the window after screenOffsetLeft dots at its own clock
            if (timing.screenOffsetLeft != 0)
            {
                const uint16_t dots = mode == M_ATM16 ? 2 : 4;
                return {static_cast<uint16_t>(timing.screenOffsetLeft / dots), static_cast<uint16_t>(timing.screenWidth / dots),
                        static_cast<uint16_t>(timing.fullFrameWidth / dots), static_cast<uint8_t>(dots)};
            }
            return {static_cast<uint16_t>(ScreenAtm::SCREEN_START_T),
                    static_cast<uint16_t>(ScreenAtm::SCREEN_END_T - ScreenAtm::SCREEN_START_T),
                    static_cast<uint16_t>(ScreenAtm::SCREEN_END_T + ScreenAtm::SCREEN_START_T),
                    static_cast<uint8_t>(mode == M_ATM16 ? 2 : 4)};

        // TS-Conf: the whole 360-dot visible line is the window (180 T at 4 px/T);
        // ScreenTSConf draws the graphics window and the border inside it
        case M_TS16:
        case M_TS256:
        case M_TSTX:
        case M_TSZX:
            return {0, 180, 180, 4};

        // Sprinter: the mode table covers the whole 736-pixel visible line (184 T at
        // 4 px/T), border squares included; ScreenSprinter draws all of it
        case M_SPRINTER:
            return {0, 184, 184, 4};

        // GMX 640x200: the ZX paper window at 5 px/T, borders at 2 px/T (gmxgeometry.h)
        case M_GMX:
            return {static_cast<uint16_t>(GmxGeometry::kPaperStartT), static_cast<uint16_t>(GmxGeometry::kPaperTStates),
                    static_cast<uint16_t>(GmxGeometry::kVisibleEndT), static_cast<uint8_t>(GmxGeometry::kPixelsPerT)};

        // Profi 512x240: the ZX paper window at 4 px/T, borders at 2 px/T
        case M_PROFIHR:
        {
            const uint16_t start = timing.screenOffsetLeft / 2;
            const uint16_t count = timing.screenWidth / 4;
            return {start, count, static_cast<uint16_t>(2 * start + count), 4};
        }

        default:
            return {static_cast<uint16_t>(timing.screenOffsetLeft / 2), static_cast<uint16_t>(timing.screenWidth / 2),
                    static_cast<uint16_t>(timing.fullFrameWidth / 2), 2};
    }
}

const VideoModeInfo& Screen::GetVideoModeInfo(VideoModeEnum mode)
{
    static const VideoModeInfo zx{"2 colors per attribute block", 16, 1, "8x8 pixels", 0, 0, 0, 6144, 768, 6912};
    static const VideoModeInfo p16{"4 bpp (16 colors per pixel)", 16, 4, "per pixel pair", 0, 0, 4, 24576, 0, 24576};
    static const VideoModeInfo pmc{"1 bpp bitmap + attribute per 8x1 cell", 16, 1, "8x1 pixels", 0, 0, 0, 6144, 6144, 12288};
    static const VideoModeInfo phr{"1 bpp (monochrome)", 2, 1, nullptr, 0, 0, 0, 0, 0, 0};
    static const VideoModeInfo p384{"2 colors per attribute block", 16, 1, "8x8 pixels", 0, 0, 0, 6144, 768, 6912};
    static const VideoModeInfo gmx{"1 bpp bitmap + attribute per 8x1 cell", 16, 1, "8x1 pixels", 0, 0, 0, 16000, 16000, 32000};
    static const VideoModeInfo profiHr{"1 bpp, per-pixel palette (16 entries)", 16, 1, "8x1 pixels", 0, 0, 0, 0, 0, 0};
    static const VideoModeInfo atm16{"4 bpp (16 colors per pixel)", 16, 4, "per pixel pair (bit-planar)", 0, 0, 4, 16000, 0, 16000};
    static const VideoModeInfo atmHr{"1 bpp bitmap + attribute per 8x1 cell", 16, 1, "8x1 pixels", 0, 0, 0, 16000, 16000, 32000};
    static const VideoModeInfo atmText{"text, 16-color ink/paper per character cell", 16, 0, "8x8 pixels (1 character cell)", 80, 25, 0, 0, 0, 0};
    static const VideoModeInfo sprinter{"per 8x8 square: 256 / 16 colors (8 palettes of 256) or text", 256, 8,
                                        "8x8 pixels (1 mode-table square)", 0, 0, 0, 0, 0, 0};
    static const VideoModeInfo none{"", 0, 0, nullptr, 0, 0, 0, 0, 0, 0};

    switch (mode)
    {
        case M_NUL:     return none;
        case M_P16:     return p16;
        case M_PMC:     return pmc;
        case M_PHR:     return phr;
        case M_P384:    return p384;
        case M_PROFIHR: return profiHr;
        case M_GMX:     return gmx;
        case M_ATM16:   return atm16;
        case M_ATMHR:   return atmHr;
        case M_ATMTX:
        case M_ATMTL:   return atmText;
        case M_SPRINTER: return sprinter;
        case M_NEXT: return zx;
        // ZX-layout modes; TSConf / GMX / Timex are not emulated yet and report
        // the ZX format until their renderers define one
        default:        return zx;
    }
}

ScreenState Screen::DescribeScreenState() const
{
    ScreenState s;
    const CONFIG& config = _context->config;
    const EmulatorState& state = _context->emulatorState;

    s.model = config.mem_model;
    s.mode = _mode;
    s.videoMode = GetVideoModeName(_mode);
    if (_mode < M_MAX)
    {
        s.width = rasterDescriptors[_mode].screenWidth;
        s.height = rasterDescriptors[_mode].screenHeight;
    }
    s.format = GetVideoModeInfo(_mode);
    s.borderColor = _borderColor;

    s.p7FFD = state.p7FFD;
    s.pEFF7 = state.pEFF7;
    s.pDFFD = state.pDFFD;
    s.pFF77 = state.pFF77;
    s.aFE = state.atm.aFE;
    s.shadowScreenCapable = HasShadowScreen(s.model);
    s.activeRamPage = GetVideoRAMPage(s.model, s.p7FFD);
    s.activeScreen = s.activeRamPage == 7 ? 1 : 0;
    s.activeRamPages = GetDisplayedRAMPages(_mode, s.model, s.p7FFD);

    s.contention = _rasterState.contentionEnabled;
    s.flashInverted = (state.frame_counter & 0x10) != 0;
    s.framesUntilFlashToggle = static_cast<uint8_t>(16 - (state.frame_counter % 16));
    return s;
}

void Screen::DescribeDisplayedMemory(std::vector<ScreenMemorySpan>& out) const
{
    // What each family's renderer reads (ScreenAtm, ScreenAlco, ScreenProfi, ScreenZX), as bytes of RAM pages. The
    // palettes live in device state, not counted here
    out.clear();
    const uint8_t p7FFD = _context->emulatorState.p7FFD;
    const uint32_t video = (p7FFD & 0x08) ? 7u : 5u;
    auto page = [&](uint32_t p, uint32_t offset, uint32_t bytes) { out.push_back({nullptr, p * 0x4000u + offset, bytes}); };
    switch (_mode)
    {
        case M_ATM16:   // the four bit-planes at {vp - 4, vp} + {0, #2000}
        case M_ATMHR:   // pixels in vp, attributes in vp - 4, both halves
            for (const uint32_t p : {video, video - 4})
            {
                page(p, 0x0000, 8000);   // 40 bytes x 200 lines a plane
                page(p, 0x2000, 8000);
            }
            break;
        case M_ATMTX:   // 25 rows of 64 bytes from #01C0 in both halves of vp; attributes from #01C0 and #21C0 of vp - 4
            for (const uint32_t p : {video, video - 4})
            {
                page(p, 0x01C0, 0x0629);   // the attributes of vp - 4 run one byte further (#01C1 + index)
                page(p, 0x21C0, 0x0629);
            }
            out.push_back({"device.EvoFontRam", 0, 4096});   // a ZX-Evo program may load its own font
            break;
        case M_ATMTL:   // ZX-Evo text linear: codes and attributes of one page, 8 or 10
            page((p7FFD & 0x08) ? 10u : 8u, 0, 0x4000);
            out.push_back({"device.EvoFontRam", 0, 4096});
            break;
        case M_P16:     // AlCo 16 colours: the ZX pixel layout in both halves of the video page and its pair
            for (const uint32_t p : {video, video ^ 1u})
            {
                page(p, 0x0000, 0x1800);
                page(p, 0x2000, 0x1800);
            }
            break;
        case M_PMC:     // hardware multicolour: pixels, and 8 x 1 attributes at #2000, in the video page
            page(video, 0x0000, 0x1800);
            page(video, 0x2000, 0x1800);
            break;
        case M_PROFIHR: // pixels in page 4 / 6; attributes in page #38 / #3A unless the board has no palette chips
            page((p7FFD & 0x08) ? 6u : 4u, 0, 0x4000);
            if (!ProfiMonochromeHires(_context->config) && _context->pMemory)
                page(((p7FFD & 0x08) ? 0x3Au : 0x38u) & _context->pMemory->GetRamMask(), 0, 0x4000);
            break;
        default:        // the ZX layout: 6,912 bytes of page 5, or 7 on a machine with a shadow screen
            page(GetVideoRAMPage(_context->config.mem_model, p7FFD), 0, 6912);
            break;
    }
}

std::vector<uint16_t> Screen::GetDisplayedRAMPages(VideoModeEnum mode, MEM_MODEL model, uint8_t p7FFD)
{
    const uint8_t effective7FFD = HasShadowScreen(model) ? p7FFD : 0;
    switch (mode)
    {
        case M_ATM16:
        case M_ATMHR:
        case M_ATMTX:
        case M_ATMTL:
        case M_P16:
        case M_PMC:
        case M_PROFIHR:
        case M_GMX:
            return GetActiveSurfaceRAMPages(mode, effective7FFD, true);
        default:
            return {GetVideoRAMPage(model, p7FFD)};
    }
}

std::vector<uint16_t> Screen::GetActiveSurfaceRAMPages(VideoModeEnum mode, uint8_t p7FFD, bool bankedZX)
{
    switch (mode)
    {
        // ATM hardware modes: bit-planes at {videoPage - 4, videoPage}
        // (DrawATM16 / DrawATMHiRes / DrawATM2Text / DrawATM3Text layout).
        // videoPage follows 7FFD bit 3 exactly like the renderers.
        case M_ATM16:
        case M_ATMHR:
        case M_ATMTX:
        {
            const uint16_t videoPage = (p7FFD & 0x08) ? 7 : 5;
            const uint16_t altPage = static_cast<uint16_t>(videoPage - 4);
            return {altPage, videoPage};
        }

        // ZX-Evo text linear: one dedicated page (ScreenAtm M_ATMTL branch)
        case M_ATMTL:
            return {static_cast<uint16_t>((p7FFD & 0x08) ? 10 : 8)};

        // Pentagon 16-color (AlCo): bit-planes at {videoPage ^ 1, videoPage}.
        // Screen 0 = pages {4, 5}, Screen 1 = {6, 7} (5^1=4, 7^1=6, unlike ATM's -4).
        case M_P16:
        {
            const uint16_t videoPage = (p7FFD & 0x08) ? 7 : 5;
            const uint16_t altPage = videoPage ^ 1;
            return {altPage, videoPage};
        }

        // Hardware multicolor: bitmap and 8x1 attributes (+0x2000) in the video page
        case M_PMC:
            return {static_cast<uint16_t>((p7FFD & 0x08) ? 7 : 5)};

        // Profi hi-res: bitmap page 4 (6 with 7FFD.3), attribute page 0x38 (0x3A)
        case M_PROFIHR:
            return (p7FFD & 0x08) ? std::vector<uint16_t>{6, 0x3A} : std::vector<uint16_t>{4, 0x38};

        // GMX 640x200: pixel page #39 (#3B with 7FFD.3), attribute page 64 above it (gmxgeometry.h)
        case M_GMX:
            return {GmxGeometry::PixelPage(p7FFD), GmxGeometry::AttrPage(p7FFD)};

        // ZX family and every other mode: fall back to the classic surface
        // (TS renderers are stubbed on master until they define one)
        default:
        {
            if (bankedZX)
                return {ScreenDigest::kScreen0RAMPage, ScreenDigest::kScreen1RAMPage};
            return {ScreenDigest::kScreen0RAMPage};
        }
    }
}

std::string Screen::GetVideoModeName(VideoModeEnum mode)
{
    std::string result;

    switch (mode)
    {
        case M_NUL:
            result = "Nul";
            break;
        case M_ZX48:
            result = "ZX";
            break;
        case M_ZX128:
            result = "ZX128";
            break;
        case M_PENTAGON128K:
            result = "Pentagon128K";
            break;
        case M_PMC:
            result = "PMC";
            break;
        case M_P16:
            result = "P16";
            break;
        case M_P384:
            result = "P384";
            break;
        case M_PHR:
            result = "PHR";
            break;
        case M_TIMEX:
            result = "Timex";
            break;
        case M_TS16:
            result = "TS16";
            break;
        case M_TS256:
            result = "TS256";
            break;
        case M_TSTX:
            result = "TSTX";
            break;
        case M_ATM16:
            result = "ATM16";
            break;
        case M_ATMHR:
            result = "ATMHR";
            break;
        case M_ATMTX:
            result = "ATMTX";
            break;
        case M_ATMTL:
            result = "ATMTL";
            break;
        case M_PROFI:
            result = "PROFI";
            break;
        case M_GMX:
            result = "GMX";
            break;
        case M_BRD:
            result = "Border";
            break;
        case M_SCORPION:
            result = "Scorpion";
            break;
        case M_PROFIHR:
            result = "PROFIHR";
            break;
        case M_TSZX:
            result = "TSZX";
            break;
        case M_SPRINTER:
            result = "Sprinter";
            break;
        case M_NEXT:
            result = "Next";
            break;
        default:
            result = "Unknown";
            break;
    }

    return result;
}

/// Replay ULA render for the whole period since last call (same as prev. CPU command complete)
/// \param fromTstate
/// \param toTstate
/// \param borderColor
void Screen::DrawPeriod(uint32_t fromTstate, uint32_t toTstate)
{
    // Turbo render decimation: hard skip for the CPU cycle of a decimated
    // turbo frame (MainLoop::RunFrame sets/clears the flag around
    // ExecuteCPUFrameCycle). Gates ALL DrawPeriod entries in one place -
    // including Screen::SetBorderColor's own UpdateScreen call, which border
    // striping loaders hit thousands of times per frame.
    if (_turboRenderSkip)
    {
        return;
    }

    // =============================================================================
    // SCREENHQ OPTIMIZATION BYPASS
    // =============================================================================
    // When ScreenHQ feature is disabled (OFF), we skip the per-t-state rendering
    // loop entirely. This bypasses ~70,000 Draw() calls per frame (one per t-state).
    //
    // WHAT IS BYPASSED:
    //   - The for loop below that calls Draw(tstate) for each t-state in the period
    //   - Draw() -> TstateCoordLUT lookup + pixel color calculation + framebuffer write
    //   - All per-t-state attribute reads for "racing the beam" multicolor effects
    //
    // WHAT HAPPENS INSTEAD:
    //   - MainLoop::OnFrameEnd() calls Screen::RenderFrameBatch()
    //   - Which calls ScreenZX::RenderScreen_Batch8() for 25x faster batch rendering
    //   - Entire 256x192 screen is rendered in one pass using 8-pixel symbols
    //
    // TRADE-OFF:
    //   - ScreenHQ=ON (default): Per-t-state, demo multicolor effects work, ~343μs/frame
    //   - ScreenHQ=OFF: Batch 8-pixel, multicolor breaks, ~13μs/frame (25x faster)
    //
    // See: docs/inprogress/2026-01-11-performance-optimizations/phase-4-5-execution-log.md
    // =============================================================================
    if (!_feature_screenhq_enabled)
    {
        return;  // Skip per-t-state rendering; batch render happens at frame end
    }

    /// region <Sanity checks>
    constexpr int MAX_FRAME_DURATION_TOLERANCE = 100;  // We can allow up to 100 t-state cycles after frame ends since
                                                       // CPU can be in the middle of current command proceesing

    [[maybe_unused]] EmulatorState& state = _context->emulatorState;
    CONFIG& config = _context->config;

    // Screen timings work with unscaled 3-byte t-state counter
    // Z80 runs at scaled speed, but screen sees unscaled t-state values
    uint32_t maxFrameDuration = config.frame + MAX_FRAME_DURATION_TOLERANCE;

    // Next frame started during current CPU command processing. Adjust to Tstate
    if (fromTstate > toTstate)
    {
        // One-t-state backward step (two on the Pentagon 2.666 LE, which holds the
        // border 2 T): ScreenZX::SetBorderColor's Pentagon +1T
        // border compensation advances _prevTstate ahead of the beam, and under
        // CPU frequency multipliers > 1 the unscaled t-state (cpu->t / multiplier)
        // advances by less than 1 per CPU command - so the next UpdateScreen
        // lands exactly one t-state behind. No forward period to render: skip
        // quietly. (Genuine frame-boundary wraps are a full frame wide and fall
        // through to the wrap handling below; anything else is a real error.)
        if (fromTstate - toTstate <= P2666Geometry::kBorderHoldT)
        {
            return;
        }

        if (toTstate < MAX_FRAME_DURATION_TOLERANCE)
        {
            toTstate = fromTstate + toTstate;
        }
        else
        {
            MLOGERROR("Screen::DrawPeriod - Incorrect fromTstate: %d and/or toTstate: %d. Tolerance: %d. Skipping period.",
                      fromTstate, toTstate, MAX_FRAME_DURATION_TOLERANCE);
            return;
        }
    }

    // A step that ends far past the frame end (the TS-Conf arbiter holding the CPU while DMA owns the bus, a long
    // wait) still had the beam draw the frame's tail: draw up to the end, not nothing (the renderers stop at their
    // own frame end)
    if (fromTstate < maxFrameDuration && toTstate >= maxFrameDuration)
        toTstate = maxFrameDuration - 1;

    if (fromTstate >= maxFrameDuration)
    {
        MLOGERROR("Screen::DrawPeriod - Incorrect fromTstate: %d and/or toTstate: %d. MAX_FRAME_DURATION: %d. Skipping period.",
                  fromTstate, toTstate, maxFrameDuration);
        return;
    }

    // Do not capture previously handled t-state (at the end of previous period. i.e. (from: to]
    if (toTstate > fromTstate)
    {
        fromTstate += 1;
    }

    /// endregion </Sanity checks>

    DrawRange(fromTstate, toTstate);
}

void Screen::DrawRange(uint32_t fromTstate, uint32_t toTstate)
{
    for (uint32_t i = fromTstate; i <= toTstate; i++)
    {
        Draw(i);
    }
}

/// ULA video frame render simulation.
/// Called after each CPU command cycle
/// Note: default implementation calls registered callback. Platform specific overrides allowed.
void Screen::Draw(uint32_t tstate)
{
    (this->*_currentDrawCallback)(tstate);
}

// Skip render
void Screen::DrawNull(uint32_t n)
{
    (void)n;
}

// Genuine Sinclair ZX Spectrum
void Screen::DrawPMC(uint32_t n)
{
    (void)n;
}

void Screen::DrawP16(uint32_t n)
{
    (void)n;
}

void Screen::DrawP384(uint32_t n)
{
    (void)n;
}

void Screen::DrawPHR(uint32_t n)
{
    (void)n;
}

void Screen::DrawTimex(uint32_t n)
{
    (void)n;
}

void Screen::DrawATM16(uint32_t n)
{
    // ATM 16-color EGA mode (320x200)
    // Memory layout: 4 "planes", each byte contains 2 PACKED pixels
    // Reference: Unreal Speccy dxr_atm0.cpp, xpeccy-plus video.c vidDrawATMega
    //
    //   Plane 0: video_page - 4, offset 0x0000 -> pixels 0,1
    //   Plane 1: video_page,     offset 0x0000 -> pixels 2,3
    //   Plane 2: video_page - 4, offset 0x2000 -> pixels 4,5
    //   Plane 3: video_page,     offset 0x2000 -> pixels 6,7
    //
    // Each byte packs 2 pixels:
    //   Pixel 0 (even): bits 0-2 + bit 6 >> 3 = 4-bit color
    //   Pixel 1 (odd):  bits 3-5 >> 3 + bit 7 >> 4 = 4-bit color

    EmulatorState& state = _context->emulatorState;
    VideoControl& video = _vid;

    // Get video page (5 or 7 based on 7FFD bit 3)
    uint8_t videoPage = (state.p7FFD & 0x08) ? 7 : 5;
    uint8_t altPage = videoPage - 4;  // Page 1 or 3

    uint8_t* plane0 = _memory->RAMPageAddress(altPage);            // pixels 0,1
    uint8_t* plane1 = _memory->RAMPageAddress(videoPage);          // pixels 2,3
    uint8_t* plane2 = _memory->RAMPageAddress(altPage) + 0x2000;   // pixels 4,5
    uint8_t* plane3 = _memory->RAMPageAddress(videoPage) + 0x2000; // pixels 6,7

    // ATM palette lookup
    const uint32_t* palette = video.clut;

    uint32_t vptr = video.vptr;

    // ATM 320x200 mode: 40 bytes per line, 200 lines
    uint32_t y = video.ygctr;
    uint32_t screenOffset = y * 40;

    for (uint32_t i = n; i > 0; i -= 4, video.t_next += 4, video.xctr++)
    {
        uint32_t x = video.xctr;
        if (x >= 40) continue;

        uint32_t offset = (screenOffset + x) & 0x1FFF;

        // Read one byte from each plane - each byte contains 2 packed pixels
        uint8_t b0 = plane0[offset];
        uint8_t b1 = plane1[offset];
        uint8_t b2 = plane2[offset];
        uint8_t b3 = plane3[offset];

        // Extract 8 pixels (2 from each plane) using ATM packed format:
        // Even pixel: bits 0-2 | (bit 6 >> 3)
        // Odd pixel:  (bits 3-5 >> 3) | (bit 7 >> 4)

        // Plane 0 -> pixels 0,1
        uint8_t color0 = (b0 & 0x07) | ((b0 & 0x40) >> 3);
        uint8_t color1 = ((b0 & 0x38) >> 3) | ((b0 & 0x80) >> 4);

        // Plane 1 -> pixels 2,3
        uint8_t color2 = (b1 & 0x07) | ((b1 & 0x40) >> 3);
        uint8_t color3 = ((b1 & 0x38) >> 3) | ((b1 & 0x80) >> 4);

        // Plane 2 -> pixels 4,5
        uint8_t color4 = (b2 & 0x07) | ((b2 & 0x40) >> 3);
        uint8_t color5 = ((b2 & 0x38) >> 3) | ((b2 & 0x80) >> 4);

        // Plane 3 -> pixels 6,7
        uint8_t color6 = (b3 & 0x07) | ((b3 & 0x40) >> 3);
        uint8_t color7 = ((b3 & 0x38) >> 3) | ((b3 & 0x80) >> 4);

        // Output 8 pixels, doubled for 640 width
        vbuf[video.buf][vptr++] = palette[color0];
        vbuf[video.buf][vptr++] = palette[color0];
        vbuf[video.buf][vptr++] = palette[color1];
        vbuf[video.buf][vptr++] = palette[color1];
        vbuf[video.buf][vptr++] = palette[color2];
        vbuf[video.buf][vptr++] = palette[color2];
        vbuf[video.buf][vptr++] = palette[color3];
        vbuf[video.buf][vptr++] = palette[color3];
        vbuf[video.buf][vptr++] = palette[color4];
        vbuf[video.buf][vptr++] = palette[color4];
        vbuf[video.buf][vptr++] = palette[color5];
        vbuf[video.buf][vptr++] = palette[color5];
        vbuf[video.buf][vptr++] = palette[color6];
        vbuf[video.buf][vptr++] = palette[color6];
        vbuf[video.buf][vptr++] = palette[color7];
        vbuf[video.buf][vptr++] = palette[color7];
    }

    video.vptr = vptr;
}

void Screen::DrawATMHiRes(uint32_t n)
{
    // ATM Hardware Multicolor mode (640x200, per-line attributes)
    // Memory layout (relative to video page):
    //   Pixels 0: video_page - 4, offset 0x0000 (page 1/3)
    //   Pixels 1: video_page,     offset 0x0000 (page 5/7)
    //   Attrs 0:  video_page - 4, offset 0x2000 (page 1/3 + 8KB)
    //   Attrs 1:  video_page,     offset 0x2000 (page 5/7 + 8KB)
    // Each byte from 2 pixel planes gives 8 pixels, with per-byte attributes

    EmulatorState& state = _context->emulatorState;
    VideoControl& video = _vid;

    // Standard ZX palette (same as DrawZX)
    static const uint32_t palette[2][8] = {{
        0x00000000, 0x000022C7, 0x00D62816, 0x00D433C7,
        0x0000C525, 0x0000C7C9, 0x00CCC82A, 0x00CACACA
    }, {
        0x00000000, 0x00002BFB, 0x00FF331C, 0x00FF40FC,
        0x0000F92F, 0x0000FBFE, 0x00FFFC36, 0x00FFFFFF
    }};

    // Get video page (5 or 7 based on 7FFD bit 3)
    uint8_t videoPage = (state.p7FFD & 0x08) ? 7 : 5;
    uint8_t altPage = videoPage - 4;  // Page 1 or 3

    uint8_t* pix0 = _memory->RAMPageAddress(altPage);         // pixel plane 0
    uint8_t* pix1 = _memory->RAMPageAddress(videoPage);       // pixel plane 1
    uint8_t* attr0 = _memory->RAMPageAddress(altPage) + 0x2000;    // attribute plane 0
    uint8_t* attr1 = _memory->RAMPageAddress(videoPage) + 0x2000;  // attribute plane 1

    uint32_t vptr = video.vptr;

    // ATM HiRes: 80 bytes per line (40 bytes * 2 planes), 200 lines
    uint32_t y = video.ygctr;  // Current line (0-199)
    uint32_t screenOffset = y * 40;

    for (uint32_t i = n; i > 0; i -= 4, video.t_next += 4, video.xctr++)
    {
        uint32_t x = video.xctr;
        if (x >= 40) continue;

        uint32_t offset = (screenOffset + x) & 0x1FFF;

        // Read pixels and attributes from both planes
        uint8_t pixels0 = pix0[offset];
        uint8_t pixels1 = pix1[offset];
        uint8_t attrib0 = attr0[offset];
        uint8_t attrib1 = attr1[offset];

        // Decode attribute (same as ZX: bit 6=bright, bits 5-3=paper, bits 2-0=ink)
        uint8_t bright0 = (attrib0 & 0x40) ? 1 : 0;
        uint8_t paper0 = (attrib0 >> 3) & 0x07;
        uint8_t ink0 = attrib0 & 0x07;
        uint32_t color_paper0 = palette[bright0][paper0];
        uint32_t color_ink0 = palette[bright0][ink0];

        uint8_t bright1 = (attrib1 & 0x40) ? 1 : 0;
        uint8_t paper1 = (attrib1 >> 3) & 0x07;
        uint8_t ink1 = attrib1 & 0x07;
        uint32_t color_paper1 = palette[bright1][paper1];
        uint32_t color_ink1 = palette[bright1][ink1];

        // Render 8 pixels from plane 0, then 8 from plane 1 (16 total, no doubling needed)
        vbuf[video.buf][vptr++] = (pixels0 & 0x80) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x40) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x20) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x10) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x08) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x04) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x02) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (pixels0 & 0x01) ? color_ink0 : color_paper0;

        vbuf[video.buf][vptr++] = (pixels1 & 0x80) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x40) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x20) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x10) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x08) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x04) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x02) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (pixels1 & 0x01) ? color_ink1 : color_paper1;
    }

    video.vptr = vptr;
}

void Screen::DrawATM2Text(uint32_t n)
{
    // ATM Text mode (80x25, 640x200 effective)
    // Memory layout:
    //   Chars 0:  video_page - 4, offset 0x0000 (page 1/3)
    //   Chars 1:  video_page,     offset 0x0000 (page 5/7)
    //   Attrs 0:  video_page - 4, offset 0x2000 (page 1/3 + 8KB)
    //   Attrs 1:  video_page,     offset 0x2000 (page 5/7 + 8KB)
    // Font is stored in SYS ROM at offset 0x1C00 (standard ZX charset)

    EmulatorState& state = _context->emulatorState;
    VideoControl& video = _vid;

    // Standard ZX palette
    static const uint32_t palette[2][8] = {{
        0x00000000, 0x000022C7, 0x00D62816, 0x00D433C7,
        0x0000C525, 0x0000C7C9, 0x00CCC82A, 0x00CACACA
    }, {
        0x00000000, 0x00002BFB, 0x00FF331C, 0x00FF40FC,
        0x0000F92F, 0x0000FBFE, 0x00FFFC36, 0x00FFFFFF
    }};

    // Get video page (5 or 7 based on 7FFD bit 3)
    uint8_t videoPage = (state.p7FFD & 0x08) ? 7 : 5;
    uint8_t altPage = videoPage - 4;

    uint8_t* chars0 = _memory->RAMPageAddress(altPage);
    uint8_t* chars1 = _memory->RAMPageAddress(videoPage);
    uint8_t* attrs0 = _memory->RAMPageAddress(altPage) + 0x2000;
    uint8_t* attrs1 = _memory->RAMPageAddress(videoPage) + 0x2000;

    // Font from SYS ROM (page 3, offset 0x1C00)
    // Note: In ATM, font is typically at 0x3D00 in ROM page 3
    uint8_t* font = _memory->ROMPageHostAddress(3) + 0x1D00;

    uint32_t vptr = video.vptr;

    // 80x25 text mode: 64 bytes per row (80 chars interleaved between 2 planes)
    // Screen has 200 lines, each character is 8 lines high
    uint32_t y = video.ygctr;
    uint32_t charRow = y / 8;        // Which text row (0-24)
    uint32_t charLine = y % 8;       // Which line within character (0-7)
    uint32_t rowOffset = charRow * 64;

    for (uint32_t i = n; i > 0; i -= 4, video.t_next += 4, video.xctr++)
    {
        uint32_t x = video.xctr;
        if (x >= 40) continue;

        uint32_t offset = (rowOffset + x) & 0x1FFF;

        // Read characters and attributes from both planes
        uint8_t char0 = chars0[offset];
        uint8_t char1 = chars1[offset];
        uint8_t attr0 = attrs0[offset];
        uint8_t attr1 = attrs1[offset];

        // Get font data for this character line
        uint8_t fontBits0 = font[char0 * 8 + charLine];
        uint8_t fontBits1 = font[char1 * 8 + charLine];

        // Decode attributes
        uint8_t bright0 = (attr0 & 0x40) ? 1 : 0;
        uint8_t paper0 = (attr0 >> 3) & 0x07;
        uint8_t ink0 = attr0 & 0x07;
        uint32_t color_paper0 = palette[bright0][paper0];
        uint32_t color_ink0 = palette[bright0][ink0];

        uint8_t bright1 = (attr1 & 0x40) ? 1 : 0;
        uint8_t paper1 = (attr1 >> 3) & 0x07;
        uint8_t ink1 = attr1 & 0x07;
        uint32_t color_paper1 = palette[bright1][paper1];
        uint32_t color_ink1 = palette[bright1][ink1];

        // Render 8 pixels from char0, then 8 from char1 (16 total, no doubling)
        vbuf[video.buf][vptr++] = (fontBits0 & 0x80) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x40) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x20) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x10) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x08) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x04) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x02) ? color_ink0 : color_paper0;
        vbuf[video.buf][vptr++] = (fontBits0 & 0x01) ? color_ink0 : color_paper0;

        vbuf[video.buf][vptr++] = (fontBits1 & 0x80) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x40) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x20) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x10) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x08) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x04) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x02) ? color_ink1 : color_paper1;
        vbuf[video.buf][vptr++] = (fontBits1 & 0x01) ? color_ink1 : color_paper1;
    }

    video.vptr = vptr;
}

void Screen::DrawATM3Text(uint32_t n)
{
    // ATM3 Text Linear mode (FF77 mode 7) - undocumented Sinclair-style text
    // Similar to ATM2 text but with linear memory layout
    // Uses simple 32-column layout like ZX-Spectrum

    EmulatorState& state = _context->emulatorState;
    VideoControl& video = _vid;

    // Standard ZX palette
    static const uint32_t palette[2][8] = {{
        0x00000000, 0x000022C7, 0x00D62816, 0x00D433C7,
        0x0000C525, 0x0000C7C9, 0x00CCC82A, 0x00CACACA
    }, {
        0x00000000, 0x00002BFB, 0x00FF331C, 0x00FF40FC,
        0x0000F92F, 0x0000FBFE, 0x00FFFC36, 0x00FFFFFF
    }};

    // Get video page
    uint8_t videoPage = (state.p7FFD & 0x08) ? 7 : 5;

    // Linear text mode uses a simpler layout
    uint8_t* charMem = _memory->RAMPageAddress(videoPage) + 0x1840;
    uint8_t* font = _memory->ROMPageHostAddress(3) + 0x1D00;

    uint32_t vptr = video.vptr;

    // 32 columns, similar to ZX
    uint32_t y = video.ygctr;
    uint32_t charRow = y / 8;
    uint32_t charLine = y % 8;

    for (uint32_t i = n; i > 0; i -= 4, video.t_next += 4, video.xctr++)
    {
        uint32_t x = video.xctr;
        if (x >= 32) continue;

        // Linear layout: characters in sequence
        uint32_t offset = ((charRow * 32 + x) + 1) & 0x1F;
        uint8_t chr = charMem[offset];

        // Get font bits
        uint8_t fontBits = font[chr * 8 + charLine];

        // Simple white on black for linear text mode
        uint32_t color_paper = palette[0][0];  // Black
        uint32_t color_ink = palette[1][7];    // Bright white

        // Render 8 pixels doubled to 16
        vbuf[video.buf][vptr++] = (fontBits & 0x80) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x80) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x40) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x40) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x20) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x20) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x10) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x10) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x08) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x08) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x04) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x04) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x02) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x02) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x01) ? color_ink : color_paper;
        vbuf[video.buf][vptr++] = (fontBits & 0x01) ? color_ink : color_paper;
    }

    video.vptr = vptr;
}

void Screen::DrawGMX(uint32_t n)
{
    (void)n;
}

/// region <Helper methods

std::string Screen::GetVideoVideoModeName(VideoModeEnum mode)
{
    static const char* const videoModeName[] = {
        "Null",                 // M_NUL
        "ZX-Spectrum 48k",      // M_ZX48
        "ZX-Spectrum 128k",     // M_ZX128
        "Pentagon 128k",        // M_PENTAGON128K
        "Pentagon multicolor",  // M_PMC
        "Pentagon 16c",         // M_P16
        "Pentagon 384x384",     // M_P384
        "Pentagon HiRes",       // M_PHR
        "Timex ULA+",           // M_TIMEX
        "TSConf 16c",           // M_TS16
        "TSConf 256c",          // M_TS256
        "TSConf Text",          // M_TSTX
        "ATM 16c",              // M_ATM16
        "ATM HiRes",            // M_ATMHR
        "ATM Text",             // M_ATMTX
        "ATM Text Linear",      // M_ATMTL
        "Profi",                // M_PROFI
        "GMX",                  // M_GMX
        "Border only",          // M_BRD
        "Scorpion 256k",        // M_SCORPION
        "Profi 512x240",        // M_PROFIHR
        "TSConf ZX",            // M_TSZX
        "Sprinter",             // M_SPRINTER
        "ZX Spectrum Next",     // M_NEXT
    };
    static_assert(std::size(videoModeName) == M_MAX, "videoModeName array size mismatch with VideoModeEnum");

    if (mode < M_MAX)
        return videoModeName[mode];

    return "";
}

std::string Screen::GetRenderTypeName(RenderTypeEnum type)
{
    // Using switch instead of C99-style designated array initializers (not supported by MSVC)
    switch (type)
    {
        case RT_BLANK:
            return "BLANK";
        case RT_BORDER:
            return "BORDER";
        case RT_SCREEN:
            return "SCREEN";
        default:
            return "";
    }
}

/// endregion </Helper methods

/// region <Debug methods>

#ifdef _DEBUG

#include <common/stringhelper.h>

#include <cstdio>

std::string Screen::DumpFramebufferInfo()
{
    std::string videoModeName = GetVideoModeName(_framebuffer.videoMode);
    std::string result =
        StringHelper::Format("VideoMode: %s; Width: %dpx; Height: %dpx; Buffer: %d bytes", videoModeName.c_str(),
                             _framebuffer.width, _framebuffer.height, _framebuffer.memoryBufferSize);

    return result;
}

void Screen::DumpFramebufferInfo(char* buffer, size_t len)
{
    std::string value = DumpFramebufferInfo();
    snprintf(buffer, len, "%s", value.c_str());
}

std::string Screen::DumpRasterState()
{
    const RasterState& state = _rasterState;

    std::string result = StringHelper::Format("RasterState: ");
    result += StringHelper::Format("VideoMode: %s; Frame: %d; Lines: %d; PerLine: %d",
                                   Screen::GetVideoVideoModeName(_mode).c_str(), state.maxFrameTiming,
                                   state.maxFrameTiming / state.tstatesPerLine, state.tstatesPerLine);

    return result;
}

void Screen::DumpRasterState(char* buffer, size_t len)
{
    std::string value = DumpFramebufferInfo();
    snprintf(buffer, len, "%s", value.c_str());
}

#endif  // _DEBUG

/// endregion </Debug methods>

/// region <Frame lifecycle>

void Screen::handleFrameStart()
{
    // Zero overhead when HUD is disabled
    if (!_feature_hud_enabled)
        return;

    _screenSwitchCount = 0;
}

void Screen::handleFrameEnd()
{
    // Zero overhead when HUD is disabled
    if (!_feature_hud_enabled || !_context)
        return;

    // Emit screen notification if any switches occurred this frame
    if (_screenSwitchCount > 0)
    {
        MessageCenter::DefaultMessageCenter().Post(
            NC_SCREEN_PAGE_CHANGED,
            new ScreenPagePayload(_context->emulatorId, _activeScreen, _screenSwitchCount));
    }
}

/// endregion </Frame lifecycle>