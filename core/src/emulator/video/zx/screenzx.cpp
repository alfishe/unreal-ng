#include "screenzx.h"
#include "emulator/video/p2666/p2666geometry.h"
#include "emulator/video/videofamily.h"
#include "emulator/video/zx/cellexpand.h"
#include "emulator/video/zx/zxgeometry.h"

#include <algorithm>
#include <cassert>
#include <cstring>

#include "common/stringhelper.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/memory/memory.h"

/// region <Constructors / Destructors>

ScreenZX::ScreenZX(EmulatorContext* context) : Screen(context)
{
    SetVideoMode(M_PENTAGON128K);
    CreateTables();
}

ScreenZX::~ScreenZX()
{
    // The memory and the CPU outlive the screen (Core::Release)
    HookCatchUp(nullptr);
}

/// endregion </Constructors / Destructors>

/// region <The event rule>

void ScreenZX::InitFrame()
{
    Screen::InitFrame();

    // A palette restored behind the decoder's back (snapshot, TTD seek): the colour tables follow it
    if (_context != nullptr && _context->config.mem_model == MM_P2666 &&
        std::memcmp(_paletteSeen, _context->emulatorState.atm.palette, sizeof(_paletteSeen)) != 0)
        RefreshProgrammablePalette();

    Z80* cpu = (_context && _context->pCore) ? _context->pCore->GetZ80() : nullptr;
    const bool on = _eventsEnabled && cpu && _memory && FamilyOf(_mode) == VideoFamily::Zx && !cpu->portInterceptor;
    HookCatchUp(on ? cpu : nullptr);
    _eventsThisFrame = on;
    _drawEveryStep = false;
    _drawAtStepEnd = false;
    // The first step of the frame starts here; the draw cursor stays where the frame before left it, as the
    // per-step draw has it (DrawPeriod takes the wrap)
    if (cpu)
        _stepEndCpuT = cpu->t;
}

void ScreenZX::SetCatchUpOnEvents(bool on)
{
    _eventsEnabled = on;
    if (on || !_eventsThisFrame)
        return;
    HookCatchUp(nullptr);
    _drawEveryStep = _drawAtStepEnd = true;
}

void ScreenZX::HookCatchUp(Z80* cpu)
{
    if (_hookedCpu && _hookedCpu != cpu)
        _hookedCpu->videoCatchUp = nullptr;
    if (_hookedMemory && (!cpu || _hookedMemory != _memory))
        _hookedMemory->SetVideoWatch(nullptr);
    _hookedCpu = cpu;
    _hookedMemory = cpu ? _memory : nullptr;
    if (_hookedCpu)
        _hookedCpu->videoCatchUp = this;
    if (_hookedMemory)
        _hookedMemory->SetVideoWatch(this);
}

void ScreenZX::CatchUpToStepStart()
{
    // UpdateScreen at the end of the step before; a cursor already there has nothing to draw
    const uint32_t stepStart = _state->CpuToBaseT(_stepEndCpuT);
    if (stepStart == _prevTstate)
        return;
    DrawPeriod(_prevTstate, stepStart);
    _prevTstate = stepStart;
}

/// endregion </The event rule>

/// @brief Override SetVideoMode to regenerate LUT when mode changes
/// This ensures the TstateCoordLUT is always in sync with the current video mode
void ScreenZX::SetVideoMode(VideoModeEnum mode)
{
    Screen::SetVideoMode(mode);  // Call base class to update _mode and _rasterState
    CreateTimingTable();         // Regenerate timing tables including LUT
    SelectRangeRenderer();

    // In the middle of a frame on the event rule (a port switched the mode): the per-step draw for the rest of it
    if (_eventsThisFrame)
        _drawEveryStep = _drawAtStepEnd = true;
}

void ScreenZX::SelectRangeRenderer()
{
    // FamilyOf is shared with the video debug mappers (VideoMapService)
    switch (FamilyOf(_mode))
    {
        case VideoFamily::None:
        case VideoFamily::TsConf:  // ScreenTSConf overrides DrawRange
        case VideoFamily::Sprinter:  // ScreenSprinter is not a ScreenZX
            _rangeRenderer = &ScreenZX::DrawRangeNull;
            break;
        case VideoFamily::Atm:
            _rangeRenderer = &ScreenZX::DrawRangeAtm;
            break;
        case VideoFamily::Profi:
            _rangeRenderer = &ScreenZX::DrawRangeProfi;
            break;
        case VideoFamily::Gmx:
            _rangeRenderer = &ScreenZX::DrawRangeGmx;
            break;
        case VideoFamily::Alco:
            _rangeRenderer = &ScreenZX::DrawRangeAlco;
            break;
        case VideoFamily::Zx:
            _rangeRenderer = _planeBEnabled ? &ScreenZX::DrawRangeZXPlaneB : &ScreenZX::DrawRangeZX;
            break;
    }
}

void ScreenZX::SetPlaneBEnabled(bool enabled)
{
    Screen::SetPlaneBEnabled(enabled);
    SelectRangeRenderer();
}

/// region <Genuine ZX-Spectrum ULA specifics>

/// Populate lookup tables for ZX-Spectrum pixel and attribute coordinates
void ScreenZX::CreateTables()
{
    // Pre-calculate line offsets for ZX-Spectrum ULA screen
    int idx = 0;
    for (int p = 0; p < 4; p++)
    {
        for (int y = 0; y < 8; y++)
        {
            for (int o = 0; o < 8; o++)
            {
                // Per-line offsets for pixel rows
                _screenLineOffsets[idx] = p * 0x800 + o * 0x100 + y * 0x20;

                // Attribute mapping
                _attrLineOffsets[idx] = 0x1800 + (p * 8 + y) * 0x20;

                idx++;
            }
        }
    }

    // Pre-calculate RGBA colors from ULA format
    for (int idx = 0; idx < 0x100; idx++)
    {
        _rgbaColors[idx] = TransformZXSpectrumColorsToRGBA(idx, true);        // Normal state colors
        _rgbaFlashColors[idx] = TransformZXSpectrumColorsToRGBA(idx, false);  // Flashing state colors

        // Plane B: the same choice, as meaning instead of RGBA
        const uint16_t bright = (idx & 0b0100'0000) ? 8 : 0;
        const uint16_t ink = (idx & 0b0000'0111) + bright;
        const uint16_t paper = ((idx >> 3) & 0b0000'0111) + bright;
        _planeBInk[idx] = static_cast<uint16_t>(kPlaneBRoleScreen | kPlaneBInk | (ink << 8) | idx);
        _planeBPaper[idx] = static_cast<uint16_t>(kPlaneBRoleScreen | (paper << 8) | idx);
    }

    // Border colours: the ink colours of the 8 border indices (the bright half repeats them; a machine with a
    // programmable palette builds all 16 in RefreshProgrammablePalette)
    for (int idx = 0; idx < 16; idx++)
        _rgbaBorderColors[idx] = _rgbaColors[idx & 0x07];
    RefreshProgrammablePalette();

    // Initialize latched border color from palette (default border = 0/black)
    _latchedBorderColorRGBA = _rgbaBorderColors[0];

    // Screen mode dependent
    CreateTimingTable();
}

/// Machines whose ZX mode goes through a 16-entry programmable palette (Pentagon 2.666 LE: every mode, the border
/// included, hardware-reference.md §6.2): ink, paper and border from EmulatorState::atm.palette, index = colour +
/// bright * 8. Other machines keep the fixed ZX colours of CreateTables
void ScreenZX::RefreshProgrammablePalette()
{
    if (_context == nullptr || _context->config.mem_model != MM_P2666)
        return;
    const uint32_t* palette = _context->emulatorState.atm.palette;
    for (int idx = 0; idx < 0x100; idx++)
    {
        const int bright = (idx & 0x40) ? 8 : 0;
        _rgbaColors[idx] = palette[(idx & 0x07) | bright];
        _rgbaFlashColors[idx] = palette[((idx >> 3) & 0x07) | bright];
    }
    for (int idx = 0; idx < 16; idx++)
        _rgbaBorderColors[idx] = palette[idx];
    std::memcpy(_paletteSeen, palette, sizeof(_paletteSeen));
    // The border latch takes the new colour of its index
    _latchedBorderColorRGBA = _rgbaBorderColors[_latchedBorderColorIndex & 0x0F];
}

// Pre-calculate render position based on t-states
// Each Z80 t-state ULA renders 2 pixels
// Color information update rate:
//   - border - each 2 pixels
//   - screen area - each 8 pixels
// Pre-calculated values contain per-line information

// Genuine ZX-Spectrum frame is: (64 + 192 + 56) * 224 = 69888 T-states
// Lines: 8 (vsync) + 8 (top border invisible) + 48 (top border) + 192 (screen) + 48 (bottom border) + 8 (raytrace)
// Each line: 16 (left border) + 128 (screen) + 16 (right border) + 48 (blank / raytrace) + 16 (hsync) T-states
void ScreenZX::CreateTimingTable()
{
    const RasterDescriptor& rasterDescriptor = rasterDescriptors[_mode];
    const RasterState& state = _rasterState;

    // Reset the WHOLE lookup table first: the fill loop below only writes
    // [0, tstatesPerLine), leaving the tail as constructor garbage on a
    // fresh instance (heap-reuse-dependent - the source of a long-standing
    // order-dependent test flake) or as stale entries from a previous mode
    // with a longer line (228 -> 224 switch)
    for (size_t i = 0; i < sizeof(_screenLineRenderers) / sizeof(_screenLineRenderers[0]); i++)
    {
        _screenLineRenderers[i] = RT_BLANK;
    }

    RenderTypeEnum type = RT_BLANK;
    // This iterates over horizontal positions (t-states per line), not vertical lines
    uint16_t tstatesPerLine = state.tstatesPerLine;

    // Guard the fill below against a raster descriptor wider than the table.
    if (tstatesPerLine > MAX_HEIGHT)
    {
        MLOGWARNING("ScreenZX::CreateTimingTable — tstatesPerLine=%u exceeds table size %u; clamping",
                    static_cast<unsigned>(tstatesPerLine), static_cast<unsigned>(MAX_HEIGHT));
        tstatesPerLine = MAX_HEIGHT;
    }

    /// region <Line renderer in screen area>

    for (uint16_t i = 0; i < tstatesPerLine; i++)
    {
        if (i >= state.blankLineAreaStart && i <= state.blankLineAreaEnd)
        {
            type = RT_BLANK;
        }
        else if (i >= state.leftBorderAreaStart && i <= state.leftBorderAreaEnd)
        {
            type = RT_BORDER;
        }
        else if (i >= state.screenLineAreaStart && i <= state.screenLineAreaEnd)
        {
            type = RT_SCREEN;
        }
        else if (i >= state.rightBorderAreaStart && i <= state.rightBorderAreaEnd)
        {
            type = RT_BORDER;
        }
        else
        {
            type = RT_BLANK;
        }

        _screenLineRenderers[i] = type;
    }

    /// endregion </Line renderer in screen area>

    // 0. Invisible - VSync and VBlank

    // 1. Top segment - top border only
    for (int lines = 0; lines < rasterDescriptor.screenOffsetTop; lines++)
    {
    }

    // 2. Middle segment - border on sides and screen area
    int screenBottom = rasterDescriptor.screenOffsetTop + rasterDescriptor.screenHeight;
    for (int lines = rasterDescriptor.screenOffsetTop; lines < screenBottom; lines++)
    {
    }

    // 3. Bottom segment - bottom border only
    for (int lines = screenBottom; lines < rasterDescriptor.fullFrameHeight; lines++)
    {
    }

    // Contention memory access pattern
    // See: https://worldofspectrum.org/faq/reference/48kreference.htm#Contention
    // See: https://faqwiki.zxnet.co.uk/wiki/Contended_memory
    //

    // Build t-state coordinate LUT for current mode
    CreateTstateLUT();
};

/// Pre-compute coordinate lookup table for each t-state in current video mode
/// This eliminates expensive division/modulo operations from the hot path
/// Called from CreateTimingTable() on mode change
void ScreenZX::CreateTstateLUT()
{
    const uint32_t maxFrameTiming = _rasterState.maxFrameTiming;

    // M_P384 renders Pentagon timing into a larger framebuffer; ATM3 AlCo modes
    // keep the ATM 312-line raster (GetTimingDescriptor)
    const RasterDescriptor& timing = GetTimingDescriptor(_mode);

    // For M_P384, we render 16 more lines from vBlank (at top) and 32 more pixels horizontally
    // No framebuffer offset needed - the extra content fills the larger buffer directly
    // The paper sits 16 lines lower in the buffer than in the other ZX modes, (48,48) -> (48,64): the extra
    // lines are border on top, the extra 32 pixels border on the right
    const int overscanExtraLines = (_mode == M_P384) ? ZxGeometry::kP384ExtraTopLines : 0;
    const int overscanExtraPixels = (_mode == M_P384) ? ZxGeometry::kP384ExtraPixels : 0;

    const uint32_t tstatesPerLine = _rasterState.tstatesPerLine;
    const uint32_t lutEnd = tstatesPerLine ? std::min<uint32_t>(maxFrameTiming, MAX_FRAME_TSTATES) : 0;

    // The T past the frame stay clear; each T of the frame is written whole below (one pass over the 1.4 MB table)
    memset(_tstateLUT + lutEnd, 0, sizeof(TstateCoordLUT) * (MAX_FRAME_TSTATES - lutEnd));
    if (lutEnd == 0)
        return;

    // For standard mode: visible starts at line 32 (after vSync+vBlank)
    // For M_P384 overscan: visible starts at line 16 (after vSync only, into vBlank)
    const int visibleStartLine = FirstStoredRasterLine();

    // Check if within visible framebuffer area (use actual framebuffer dimensions)
    // For M_P384, we render 32 more pixels per line (from what's normally hBlank)
    const int visibleWidth = timing.fullFrameWidth + overscanExtraPixels;
    const int visibleHeight = timing.fullFrameHeight + overscanExtraLines;

    // Line by line (line 0 = start of vSync), T by T within the line: no division per T
    uint32_t t = 0;
    for (uint32_t lineInFrame = 0; t < lutEnd; lineInFrame++)
    {
        const int framebufferY = static_cast<int>(lineInFrame) - visibleStartLine;
        const bool lineVisible = framebufferY >= 0 && framebufferY < visibleHeight;
        for (uint32_t tInLine = 0; tInLine < tstatesPerLine && t < lutEnd; tInLine++, t++)
        {
            TstateCoordLUT entry{};

            // No horizontal offset - just extend the visible width
            const int pixelInLine = static_cast<int>(tInLine * _rasterState.pixelsPerTState);
            const int framebufferX = pixelInLine;

            if (lineVisible && framebufferX < visibleWidth)
            {
                entry.framebufferX = static_cast<uint16_t>(framebufferX);
                entry.framebufferY = static_cast<uint16_t>(framebufferY);

                // Check if within ZX screen area (using timing boundaries); a hidden paper is border
                if (!_paperHidden && t >= _rasterState.screenAreaStart && t <= _rasterState.screenAreaEnd)
                {
                    const uint16_t pixelX = pixelInLine;  // Use pixel position for screen detection

                    if (pixelX >= timing.screenOffsetLeft && pixelX < (timing.screenOffsetLeft + timing.screenWidth))
                    {
                        const uint16_t zxX = pixelX - timing.screenOffsetLeft;
                        const uint16_t zxY = (t - _rasterState.screenAreaStart) / tstatesPerLine;

                        if (zxX <= 255 && zxY < 192)
                        {
                            entry.zxX = zxX;
                            entry.zxY = static_cast<uint8_t>(zxY);
                            entry.symbolX = static_cast<uint8_t>(zxX / 8);
                            entry.pixelXBit = static_cast<uint8_t>(zxX % 8);
                            entry.renderType = RT_SCREEN;
                            entry.screenOffset = _screenLineOffsets[zxY];
                            entry.attrOffset = _attrLineOffsets[zxY];
                        }
                        else
                        {
                            // Should not happen for valid t-states
                            entry.renderType = RT_BORDER;
                            entry.zxX = UINT16_MAX;
                            entry.zxY = 255;
                        }
                    }
                    else
                    {
                        // Left/right border within screen lines
                        entry.renderType = RT_BORDER;
                        entry.zxX = UINT16_MAX;
                        entry.zxY = 255;
                    }
                }
                else
                {
                    // Top/bottom border
                    entry.renderType = RT_BORDER;
                    entry.zxX = UINT16_MAX;
                    entry.zxY = 255;
                }
            }
            else
            {
                // Invisible area (VSync, VBlank, HSync, HBlank)
                entry.framebufferX = UINT16_MAX;
                entry.framebufferY = 0;
                entry.renderType = RT_BLANK;
                entry.zxX = UINT16_MAX;
                entry.zxY = 255;
            }
            _tstateLUT[t] = entry;
        }
    }

    // The runs, from the end: a T continues the run of the next one when both are blank, or both are of one visible
    // kind and the next one draws the following pixels of the same row
    for (uint32_t t = lutEnd; t-- > 0;)
    {
        TstateCoordLUT& entry = _tstateLUT[t];
        entry.run = 1;
        if (t + 1 >= lutEnd)
            continue;
        const TstateCoordLUT& next = _tstateLUT[t + 1];
        if (next.renderType != entry.renderType || next.run == 255)
            continue;
        const bool continues = entry.renderType == RT_BLANK ||
                               (next.framebufferY == entry.framebufferY &&
                                next.framebufferX == entry.framebufferX + _rasterState.pixelsPerTState);
        if (continues)
            entry.run = static_cast<uint8_t>(next.run + 1);
    }
}

// ZX-Spectrum 48k ULA screen addressing:
// Where: X - 5'bits [0:31] - X-coordinate in 1x8 blocks, Y - 8'bits [0:191] - Y coordinate in pixel lines
// Address bits:   15   14   13   12   11   10    9    8    7    6    5    4    3    2    1    0
// Coord. bits:     0    1    0   Y7   Y6   Y2   Y1   Y0   Y5   Y4   Y3   X4   X3   X2   X1   X0

// Alternative view:
// Where: C - 5'bits [0:31] - column coordinate in 1x8 blocks, L - 5'bits [0:31] - Line number, P - 3'bits [0:7] - pixel
// row within the line Address bits:   15   14   13   12   11   10    9    8    7    6    5    4    3    2    1    0
// Coord. bits:     0    1    0   L4   L3   P2   P1   P0   L2   L1   L0   C4   C3   C2   C1   C0

/// Calculate address in Z80 address space for pixel with coordinates (x, y)
/// \param x X-coordinate
/// \param y Y-coordinate
/// \param baseAddress Screen base address (0x4000 for ZX48 screen (Bank 5) and 0xC000 (Bank 7)). Default value: 0x4000
/// \return Address for correspondent coordinates adjusted to current screen base offset
uint16_t ScreenZX::CalculateXYScreenAddress(uint8_t x, uint8_t y, uint16_t baseAddress)
{
    uint16_t result = baseAddress;
    uint8_t symbolX = x >> 3;

    // Check for invalid coordinates. (X: [0;31] => 32 * 8 pixel bits in line; Y: [0:191])
    if (symbolX < 32 && y < 192)
    {
        uint16_t x0x1x2x3x4 = symbolX & 0b0001'1111;
        uint8_t y0y1y2 = y & 0b0000'0111;
        uint8_t y3y4y5 = y & 0b0011'1000;
        uint8_t y6y7 = y & 0b1100'0000;

        uint8_t loByte = (y3y4y5 << 2) | x0x1x2x3x4;
        uint16_t hiByte = (y6y7 >> 3) | y0y1y2;

        result = baseAddress + (hiByte << 8) + loByte;
    }

    return result;
}

/// Lookup table optimized version to calculate address in Z80 address space for pixel with coordinates (x, y)
/// \param x X-coordinate
/// \param y Y-coordinate
/// \param baseAddress Screen base address (0x4000 for ZX48 screen (Bank 5) and 0xC000 (Bank 7)). Default value: 0x4000
/// \return Address for correspondent coordinates adjusted to current screen base offset
uint16_t ScreenZX::CalculateXYScreenAddressOptimized(uint8_t x, uint8_t y, uint16_t baseAddress)
{
    /*
    uint8_t symbolX = x >> 3;

    uint16_t result = baseAddress + _screenLineOffsets[y] + symbolX;

    return result;
     */

    return baseAddress + _screenLineOffsets[y] + (x >> 3);
}

// ZX-Spectrum 48k ULA color addressing:
// Where: L - 5'bits [0:24] - Line coordinate, C - 5'bits [0:31] - Column coordinate
// Address bits:   15   14   13   12   11   10    9    8    7    6    5    4    3    2    1    0
// Coord. bits:     0    1    0    1    1    0   L4   L3   L2   L1   L0   C4   C3   C2   C1   C0

/// Calculate address in Z80 address space for color atrributes corresponding to pixel with coordinates (x, y)
/// \param x X-coordinate
/// \param y Y-coordinate
/// \param baseAddress Screen base address (0x4000 for ZX48 screen (Bank 5) and 0xC000 (Bank 7)). Default value: 0x4000
/// \return Address for correspondent coordinates adjusted to current screen base offset
uint16_t ScreenZX::CalculateXYColorAttrAddress(uint8_t x, uint8_t y, uint16_t baseAddress)
{
    uint16_t result = baseAddress + 0x1800;
    uint8_t c = x >> 3;
    uint8_t l = y >> 3;

    // Check for invalid coordinates. (C: [0:31]; L: [0:23])
    if (c < 32 && l < 24)
    {
        uint16_t hiByte = 0x18 | (l >> 3);
        uint8_t loByte = (l << 5) | c;

        result = (baseAddress + (hiByte << 8)) | loByte;
    }

    return result;
}

/// Lookup table optimized to calculate address in Z80 address space for color atrributes corresponding to pixel with
/// coordinates (x, y)
/// \param x X-coordinate
/// \param y Y-coordinate
/// \param baseAddress Screen base address (0x4000 for ZX48 screen (Bank 5) and 0xC000 (Bank 7)). Default value: 0x4000
/// \return Address for correspondent coordinates adjusted to current screen base offset
uint16_t ScreenZX::CalculateXYColorAttrAddressOptimized(uint8_t x, uint8_t y, uint16_t baseAddress)
{
    /*
    uint8_t symbolX = x >> 3;

    // Lookup table values already have offset 0x1800 applied
    uint16_t result = baseAddress + _attrLineOffsets[y] + symbolX;

    return result;
    */

    return baseAddress + _attrLineOffsets[y] + (x >> 3);
}

// ZX-Spectrum 48k ULA color bits
// Where: P [0:7] - paper/background color; I [0:7] - ink/foreground color; B [0:1] - brightness; F [0:1] - flashing
// Color attr bits:    7    6    5    4    3    2    1    0
// Data bits:          F    B   P2   P1   P0   I2   I1   I0

// Alternative view:
// Color attr bits:    7        6         5         4         3       2       1       0
// Data bits:          F        B   Paper-G   Paper-R   Paper-B   Ink-G   Ink-R   Ink-B

/// Transforms ZX-Spectrum color to RGBA using palette information
/// \param attribute ZX-Spectrum ULA color byte information
/// \param isPixelSet determines whether pixel has paper/background or ink/foreground color
/// \return RGbA color for the pixel
uint32_t ScreenZX::TransformZXSpectrumColorsToRGBA(uint8_t attribute, bool isPixelSet)
{
    // ABGR32 (Little-endian) or RGBA32 (Big-endian)
    // Alpha - #FF - opaque, #00 - transparent
    // One palette for the renderer and the video mappers (zxgeometry.h)
    const auto& palette = ZxGeometry::kPalette;
    //    { // MSB RGBA encoded colors
    //        //     Black,       Blue,        Red,    Magenta,      Green,       Cyan,     Yellow,      White
    //        { 0x000000FF, 0x0022C7FF, 0xD62816FF, 0xD433C7FF, 0x00C525FF, 0x00C7C9FF, 0xCCC82AFF, 0xCACACAFF },  //
    //        Brightness = 0 { 0x000000FF, 0x002BFBFF, 0xFF331CFF, 0xFF40FCFF, 0x00F92FFF, 0x00FBFEFF, 0xFFFC36FF,
    //        0xFFFFFFFF }   // Brightness = 1
    //    };

    uint32_t result = 0;

    uint8_t paper = (attribute & 0b0011'1000) >> 3;
    uint8_t ink = attribute & 0b0000'0111;
    bool brightness = (attribute & 0b0100'0000) > 0;
    [[maybe_unused]] bool flash = (attribute & 0b1000'0000) > 0;

    // Set the resulting pixel color based on ZX-Spectrum pixel information (not set => paper color, set => ink color)
    uint8_t paletteIndex = isPixelSet ? ink : paper;
    result = palette[brightness][paletteIndex];

    return result;
}

/// Determine RGBA color for pixel with x,y coordinates on ZX-Spectrum screen
/// \param x X pixel coordinate
/// \param y Y pixel coordinate
/// \param baseAddress screen offset
/// \return pixel RGBA color
uint32_t ScreenZX::GetZXSpectrumPixel(uint8_t x, uint8_t y, uint16_t baseAddress)
{
    Memory& memory = *_context->pMemory;

    uint32_t result = 0x00000000;

    // Pixel bit index is in the lowest 3 bits of address [0:2]
    uint8_t pixelIndex = baseAddress & 0b0000'0000'0000'0111;
    uint16_t pixelAddress = CalculateXYScreenAddress(x, y, baseAddress);
    uint16_t colorAddress = CalculateXYColorAttrAddress(x, y, baseAddress);

    // Fetch pixel and color data from Z80 memory
    uint8_t pixelByteValue = memory.DirectReadFromZ80Memory(pixelAddress);
    uint8_t colorByteValue = memory.DirectReadFromZ80Memory(colorAddress);

    // Masking only pixel specified (from 1x8 byte block)
    bool isPixelSet = pixelByteValue & (1 << pixelIndex);
    result = TransformZXSpectrumColorsToRGBA(colorByteValue, isPixelSet);

    return result;
}

/// Optimized version to determine RGBA color for pixel with x,y coordinates on ZX-Spectrum screen
/// \param x X pixel coordinate
/// \param y Y pixel coordinate
/// \param baseAddress screen offset
/// \return pixel RGBA color
uint32_t ScreenZX::GetZXSpectrumPixelOptimized(uint8_t x, uint8_t y, uint16_t baseAddress)
{
    Memory& memory = *_context->pMemory;

    uint32_t result = 0x00000000;

    // Pixel bit index is in the lowest 3 bits of address [0:2]
    uint8_t pixelIndex = baseAddress & 0b0000'0000'0000'0111;
    uint16_t pixelAddress = CalculateXYScreenAddressOptimized(x, y, baseAddress);
    uint16_t colorAddress = CalculateXYColorAttrAddressOptimized(x, y, baseAddress);

    // Fetch pixel and color data from Z80 memory
    uint8_t pixelByteValue = memory.DirectReadFromZ80Memory(pixelAddress);
    uint8_t colorByteValue = memory.DirectReadFromZ80Memory(colorAddress);

    // Masking only pixel specified (from 1x8 byte block)
    bool isPixelSet = pixelByteValue & (1 << pixelIndex);
    result = TransformZXSpectrumColorsToRGBA(colorByteValue, isPixelSet);

    return result;
}

uint16_t ScreenZX::FirstStoredRasterLine() const
{
    const uint16_t first = Screen::FirstStoredRasterLine();
    return _mode == M_P384 ? static_cast<uint16_t>(first - ZxGeometry::kP384ExtraTopLines) : first;
}

/// Transform t-state timing position to coordinates in framebuffer (if drawing position is within framebuffer)
/// \param tstate
/// \param x
/// \param y
/// \return
bool ScreenZX::TransformTstateToFramebufferCoords(uint32_t tstate, uint16_t* x, uint16_t* y)
{
    *x = 0;
    *y = 0;
    if (tstate >= _rasterState.maxFrameTiming || _rasterState.tstatesPerLine == 0)
        return false;

    // Vertical: the mode's timing descriptor (P384 = Pentagon, ATM3 AlCo = ATM raster).
    // Horizontal: borders at 2 px/T around the display window, the window at its own
    // pixel clock, stored where the mode's framebuffer keeps it (ATM stores the
    // window only, Profi hires 512 px between 48 px borders).
    const RasterDescriptor& storage = rasterDescriptors[_mode];
    const int line = static_cast<int>(tstate / _rasterState.tstatesPerLine) - FirstStoredRasterLine();
    const int t = static_cast<int>(tstate % _rasterState.tstatesPerLine);
    const int paperStart = _rasterState.screenLineAreaStart;
    const int paperEnd = _rasterState.screenLineAreaEnd + 1;
    const int dot = _rasterState.pixelsPerTState;

    int column;
    if (t < paperStart)
        column = storage.screenOffsetLeft - (paperStart - t) * dot;
    else if (t < paperEnd)
        column = storage.screenOffsetLeft + (t - paperStart) * _rasterState.paperDotsPerT;
    else
        column = storage.screenOffsetLeft + storage.screenWidth + (t - paperEnd) * dot;

    if (line < 0 || line >= storage.fullFrameHeight || column < 0 || column >= storage.fullFrameWidth)
        return false;

    *x = static_cast<uint16_t>(column);
    *y = static_cast<uint16_t>(line);
    return true;
}

bool ScreenZX::TransformTstateToZXCoords(uint32_t tstate, uint16_t* zxX, uint16_t* zxY)
{
    bool result = false;
    *zxX = 0;
    *zxY = 0;

    if (tstate >= _rasterState.screenAreaStart && tstate <= _rasterState.screenAreaEnd)
    {
        RasterDescriptor rasterDescriptor = rasterDescriptors[_mode];
        const uint16_t pixelX = (tstate % _rasterState.tstatesPerLine) * _rasterState.pixelsPerTState;

        if (pixelX >= rasterDescriptor.screenOffsetLeft &&
            pixelX < (rasterDescriptor.screenOffsetLeft + rasterDescriptor.screenWidth))
        {
            // Translate framebuffer coordinate to ZX screen coordinate by subtracting left border width
            const uint16_t x = pixelX - rasterDescriptor.screenOffsetLeft;

            // Translate raster line to ZX screen line
            const uint16_t y = (tstate - _rasterState.screenAreaStart) / _rasterState.tstatesPerLine;

            if (x <= 255 && y < 192)
            {
                *zxX = x;
                *zxY = y;

                result = true;
            }
            else
            {
                std::string error = StringHelper::Format("Invalid coordinates - x: %d, y: %d", x, y);
                throw std::logic_error(error);
            }
        }
    }

    return result;
}

uint32_t ScreenZX::GetPixelOrBorderColorForTState(uint32_t tstate)
{
    uint32_t result = spec_colors[0];

    if (IsOnScreenByTiming(tstate))
    {
        // Get pixel and attribute information from ZX Spectrum screen memory
    }
    else
    {
        // It's border
        result = _rgbaBorderColors[_borderColor & 0x0F];
    }

    return result;
}

RenderTypeEnum ScreenZX::GetLineRenderTypeByTiming(uint32_t tstate)
{
    RenderTypeEnum result = RT_BLANK;

    if (tstate >= _rasterState.blankAreaStart && tstate <= _rasterState.blankAreaEnd)
    {
        result = RT_BLANK;
    }
    else if (tstate >= _rasterState.topBorderAreaStart && tstate <= _rasterState.topBorderAreaEnd)
    {
        result = RT_BORDER;
    }
    else if (tstate >= _rasterState.screenAreaStart && tstate <= _rasterState.screenAreaEnd)
    {
        result = RT_SCREEN;
    }
    else if (tstate >= _rasterState.bottomBorderAreaStart && tstate <= _rasterState.bottomBorderAreaEnd)
    {
        result = RT_BORDER;
    }
    else
    {
        result = RT_BLANK;

        CONFIG& config = _context->config;
        if (_rasterState.maxFrameTiming <= config.frame)
        {
            MLOGWARNING("GetRenderTypeByTiming: t-state %d is outside of acceptable frame timings [0; %d]", tstate,
                        _rasterState.maxFrameTiming - 1);
        }
        else
        {
            std::string error =
                StringHelper::Format("tstate: %d is out of config.frame: %d (_rasterState.maxFrametiming: %d)", tstate,
                                     config.frame, _rasterState.maxFrameTiming);
            throw std::logic_error(error);
        }
    }

    return result;
}

RenderTypeEnum ScreenZX::GetRenderType(uint16_t line, uint16_t col)
{
    RenderTypeEnum result = RT_BLANK;

    /// region <Sanity checks>
    if (col >= _rasterState.tstatesPerLine)
    {
        std::string error =
            StringHelper::Format("col: %d cannot be greater than tstatesPerLine: %d", _rasterState.tstatesPerLine);
        throw std::logic_error(error);
    }
    /// endregion </Sanity checks>

    uint16_t lineStart = _rasterState.tstatesPerLine * line;
    [[maybe_unused]] uint16_t lineEnd = lineStart + _rasterState.tstatesPerLine - 1;
    uint32_t posTstate = lineStart + col;

    RenderTypeEnum lineType = GetLineRenderTypeByTiming(posTstate);
    if (lineType != RT_BLANK)
    {
        // If line is in visible area (Border / screen) - determine exact ray position and correspondent render type
        // Clamp to array bounds to avoid reading garbage if col exceeds table size
        uint16_t clampedCol = (col < MAX_HEIGHT) ? col : (MAX_HEIGHT - 1);
        RenderTypeEnum posType = _screenLineRenderers[clampedCol];

        result = posType;
    }

    return result;
}

bool ScreenZX::IsOnScreenByTiming(uint32_t tstate)
{
    bool result = false;

    if (tstate < _rasterState.maxFrameTiming)
    {
        if (tstate >= _rasterState.screenAreaStart && tstate <= _rasterState.screenAreaEnd)
        {
            uint8_t col = tstate % _rasterState.tstatesPerLine;

            if (col >= _rasterState.screenLineAreaStart && col <= _rasterState.screenLineAreaEnd)
            {
                result = true;
            }
        }
    }

    return result;
}

/// endregion </Genuine ZX-Spectrum ULA specifics>

/// region <Screen class methods override>

/// @brief Set border color with Pentagon-specific 1T delay compensation
/// @param color Border color (bits 0-2 used)
/// @see docs/timing/pentagon-border-timing.md for full timing analysis
void ScreenZX::SetBorderColor(uint8_t color)
{
    // Flush pending pixels with the OLD border color
    UpdateScreen();

    // Pentagon-class ULAs: render one additional T-state (2 pixels) with the OLD color.
    // INT timing is quantized to 4T due to HALT instruction, but border effects need
    // 1T precision. This compensates for the 2-pixel border-ahead-of-paper offset
    // visible in demos like "Across The Edge" by Demarche.
    // See: docs/timing/pentagon-border-timing.md
    if (_mode == M_PENTAGON128K || _mode == M_PMC || _mode == M_P16 ||
        _mode == M_P384 || _mode == M_PHR)
    {
        // Pentagon 2.666 LE: the border goes through the line buffer border_buf and shows 3.25 T after the FE latch
        // (P2666Geometry::kBorderHoldT), measured on zx_main in ghdl
        const uint32_t hold = _geometryModel == MM_P2666 ? P2666Geometry::kBorderHoldT : 1;
        const uint32_t lastOld = std::min<uint32_t>(_prevTstate + hold, _rasterState.maxFrameTiming - 1);
        if (lastOld > _prevTstate)
        {
            DrawRange(_prevTstate + 1, lastOld);  // Render T+1 (.. T+hold) with OLD color
            _prevTstate = lastOld;
        }
    }

    _borderColor = color & _borderMask;
    NoteVideoWrite();

    // The event rule: this step is drawn at its end as well, as the per-step draw would (Screen::NoteStepEnd)
    if (_eventsThisFrame)
        _drawAtStepEnd = true;
}

/// Emulate ULA video signal generator
/// Note: ULA is drawing 2 pixels per t-state @ 3.5MHz
/// See: http://www.zxdesign.info/vidparam.shtml
void ScreenZX::UpdateScreen()
{
    // Get current t-state (value corresponds to CPU cycles relative to current video frame)
    uint32_t tstate = GetCurrentTstate();

    // Allow renderer to do its job. Cover whole period between previous call and current one
    DrawPeriod(_prevTstate, tstate);

    // Store t-state position for next call
    _prevTstate = tstate;
    _drawAtStepEnd = _drawEveryStep;
}

/// Render for single t-state (ULA draws 2 pixels per each t-state)
/// @param tstate Clock time mark
void ScreenZX::Draw(uint32_t tstate)
{
    DrawRange(tstate, tstate);
}

void ScreenZX::DrawRange(uint32_t fromTstate, uint32_t toTstate)
{
    const uint32_t frameEnd = std::min<uint32_t>(_rasterState.maxFrameTiming, MAX_FRAME_TSTATES);
    if (fromTstate >= frameEnd)
        return;
    if (toTstate >= frameEnd)
        toTstate = frameEnd - 1;
    if (fromTstate > toTstate)
        return;

    (this->*_rangeRenderer)(fromTstate, toTstate);
}

void ScreenZX::DrawRangeNull(uint32_t fromTstate, uint32_t toTstate)
{
    (void)fromTstate;
    (void)toTstate;
}

void ScreenZX::DrawRangeAtm(uint32_t fromTstate, uint32_t toTstate)
{
    if (!_atmScreen)
        _atmScreen = std::make_unique<ScreenAtm>(_context, _memory);
    // The timing descriptor: same storage geometry as rasterDescriptors[_mode], and the ATM450's
    // shorter vertical blank (docs/inprogress/2026-10-01-atm450/frame-timing-protection.md)
    _atmScreen->DrawRange(fromTstate, toTstate, _mode, GetTimingDescriptor(_mode), _framebuffer);
}

void ScreenZX::DrawRangeProfi(uint32_t fromTstate, uint32_t toTstate)
{
    if (!_profiScreen)
        _profiScreen = std::make_unique<ScreenProfi>(_context, _memory);
    _profiScreen->DrawRange(fromTstate, toTstate, rasterDescriptors[_mode], _framebuffer, _borderColor);
}

void ScreenZX::DrawRangeGmx(uint32_t fromTstate, uint32_t toTstate)
{
    if (!_gmxScreen)
        _gmxScreen = std::make_unique<ScreenGmx>(_context, _memory);
    _gmxScreen->DrawRange(fromTstate, toTstate, rasterDescriptors[_mode], _framebuffer, _borderColor, _vid.flash != 0);
}

void ScreenZX::DrawRangeAlco(uint32_t fromTstate, uint32_t toTstate)
{
    if (!_alcoScreen)
        _alcoScreen = std::make_unique<ScreenAlco>(_context, _memory);
    _alcoScreen->DrawRange(fromTstate, toTstate, _mode, _tstateLUT, rasterDescriptors[_mode].fullFrameWidth,
                           _framebuffer, _vid.flash != 0);
}

/// Sinclair / Pentagon ULA: one T-state = two pixels via the pre-computed LUT.
/// Member state is copied to locals for the whole range: stores into the
/// framebuffer could alias members, which would force a reload on every T.
void ScreenZX::DrawRangeZX(uint32_t fromTstate, uint32_t toTstate)
{
    DrawRangeZXImpl<false>(fromTstate, toTstate);
}

void ScreenZX::DrawRangeZXPlaneB(uint32_t fromTstate, uint32_t toTstate)
{
    DrawRangeZXImpl<true>(fromTstate, toTstate);
}

/// PlaneB = false is the plain renderer; PlaneB = true also writes what it drew
/// into plane B, in the same pass (ZX DLSS). Two instantiations, chosen by
/// SelectRangeRenderer, so the disabled path carries no extra check.
///
/// Multicolor stays exact: video RAM and the border cannot change inside one call (Screen::DrawRange's contract),
/// so a cell's bytes read at its first T are what the T-by-T path reads there. A program rewriting attributes
/// behind the beam cuts the frame into calls at its writes (CatchUpToStepStart); the blocks below (a whole cell,
/// the whole cells of a run) only group T of one call. Each cell still latches at its first T; a range ending
/// inside a cell draws its tail T by T and leaves the latch for the next call; snow takes the T-by-T path.
template <bool PlaneB>
void ScreenZX::DrawRangeZXImpl(uint32_t fromTstate, uint32_t toTstate)
{
    uint32_t* const fb = reinterpret_cast<uint32_t*>(_framebuffer.memoryBuffer);
    uint16_t* const planeB = PlaneB ? _planeB.data() : nullptr;
    const size_t fbWidth = rasterDescriptors[_mode].fullFrameWidth;
    const TstateCoordLUT* const lut = _tstateLUT;
    const uint8_t* const zxScreen = _activeScreenMemoryOffset;
    const uint32_t* const inkColors = _rgbaColors;
    const uint32_t* const paperColors = _rgbaFlashColors;
    const uint32_t tstatesPerLine = _rasterState.tstatesPerLine;
    const uint8_t borderStep = _rasterState.borderUpdateTStates;
    const uint8_t borderPhase = borderStep / 2;
    const uint8_t borderColor = _borderColor;
    const uint32_t borderColorRGBA = _rgbaBorderColors[borderColor & 0x0F];

    // ULA latches: pixel + attribute bytes once per 8-pixel cell (HDL
    // fetch-latch-shift), border color at 4T phase 2 on Ferranti ULAs
    // (MiSTer hc_next[2:0] == 4), every T on Pentagon-class logic
    uint8_t pixels = _latchedPixels;
    uint8_t attributes = _latchedAttributes;
    uint8_t lastSymbolX = _lastLatchSymbolX;
    uint8_t lastZxY = _lastLatchZxY;
    uint32_t latchedBorderRGBA = _latchedBorderColorRGBA;
    uint8_t latchedBorderIndex = _latchedBorderColorIndex;

    // Plane B values of the latched cell, looked up once per cell with the latch
    [[maybe_unused]] uint16_t inkB = PlaneB ? _planeBInk[attributes] : 0;
    [[maybe_unused]] uint16_t paperB = PlaneB ? _planeBPaper[attributes] : 0;
    // ULA snow (docs/inprogress/2026-09-29-ula-snow/tdd.md): the marks the CPU's refresh cycles left this frame.
    // A cell is fetched before it is drawn, so its mark is in place before the range reaches it
    const UlaContention* const snow =
        (_context->pUlaContention && _context->pUlaContention->HasSnow()) ? _context->pUlaContention : nullptr;

    for (uint32_t t = fromTstate; t <= toTstate; ++t)
    {
        const TstateCoordLUT& e = lut[t];
        if (e.renderType == RT_BLANK)
        {
            t += e.run - 1u;  // the rest of the blank run in one step
            continue;
        }

        const size_t pixel = e.framebufferY * fbWidth + e.framebufferX;
        uint32_t* const out = fb + pixel;
        if (e.renderType == RT_SCREEN)
        {
            // The whole cells of the run in the range, without the LUT: a run is the next pixels of one row, so its
            // cells follow each other on one ZX line. Each is latched at its first T, as the T-by-T path does
            const uint32_t cells = (e.pixelXBit == 0 && !snow) ? std::min<uint32_t>(e.run, toTstate - t + 1u) / 4u : 0;
            if (cells != 0)
            {
                for (uint32_t c = 0; c < cells; c++)
                {
                    const uint8_t symbolX = static_cast<uint8_t>(e.symbolX + c);
                    if (symbolX != lastSymbolX || e.zxY != lastZxY)
                    {
                        pixels = zxScreen[e.screenOffset + symbolX];
                        attributes = zxScreen[e.attrOffset + symbolX];
                        lastSymbolX = symbolX;
                        lastZxY = e.zxY;
                        if constexpr (PlaneB)
                        {
                            inkB = _planeBInk[attributes];
                            paperB = _planeBPaper[attributes];
                        }
                    }
                    const uint32_t ink = inkColors[attributes];
                    const uint32_t paper = paperColors[attributes];
                    cellexpand::Expand8(pixels, ink, paper, out + 8u * c);
                    if constexpr (PlaneB)
                        cellexpand::Expand8(pixels, inkB, paperB, planeB + pixel + 8u * c);
                }
                t += 4u * cells - 1u;
                continue;
            }

            if (e.symbolX != lastSymbolX || e.zxY != lastZxY)
            {
                pixels = zxScreen[e.screenOffset + e.symbolX];
                attributes = zxScreen[e.attrOffset + e.symbolX];
                if (snow) [[unlikely]]
                {
                    uint16_t pixelOffset = static_cast<uint16_t>(e.screenOffset + e.symbolX);
                    uint16_t attrOffset = static_cast<uint16_t>(e.attrOffset + e.symbolX);
                    if (snow->SnowOffsets(e.zxY, e.symbolX, pixelOffset, attrOffset))
                    {
                        pixels = zxScreen[pixelOffset];
                        attributes = zxScreen[attrOffset];
                    }
                }
                lastSymbolX = e.symbolX;
                lastZxY = e.zxY;
                if constexpr (PlaneB)
                {
                    inkB = _planeBInk[attributes];
                    paperB = _planeBPaper[attributes];
                }
            }

            const uint32_t ink = inkColors[attributes];
            const uint32_t paper = paperColors[attributes];

            // A whole cell in the range (its first T, and the T three on is its last, two pixels on each): the eight
            // pixels at once, as the four T would draw them from the one latch
            if (e.pixelXBit == 0 && toTstate - t >= 3)
            {
                const TstateCoordLUT& last = lut[t + 3];
                if (last.renderType == RT_SCREEN && last.pixelXBit == 6 && last.symbolX == e.symbolX &&
                    last.zxY == e.zxY && last.framebufferY == e.framebufferY &&
                    last.framebufferX == e.framebufferX + 6)
                {
                    for (uint32_t i = 0; i < 8; i++)
                    {
                        const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>((pixels >> (7 - i)) & 1));
                        out[i] = (ink & mask) | (paper & ~mask);
                        if constexpr (PlaneB)
                            planeB[pixel + i] = static_cast<uint16_t>((inkB & mask) | (paperB & ~mask));
                    }
                    t += 3;
                    continue;
                }
            }

            // Branch-free: the pixel bit becomes an all-ones / all-zeros mask
            const uint32_t bit0 = (pixels << e.pixelXBit) & 0x80;
            const uint32_t mask0 = static_cast<uint32_t>(-static_cast<int32_t>(bit0 >> 7));
            out[0] = (ink & mask0) | (paper & ~mask0);
            const uint32_t bit1 = (pixels << (e.pixelXBit + 1)) & 0x80;
            const uint32_t mask1 = static_cast<uint32_t>(-static_cast<int32_t>(bit1 >> 7));
            out[1] = (ink & mask1) | (paper & ~mask1);
            if constexpr (PlaneB)
            {
                // SIMD-CANDIDATE(O-13): same masks as the RGBA write, 16-bit lanes;
                // a per-cell (8 pixel) store would halve the work
                planeB[pixel] = static_cast<uint16_t>((inkB & mask0) | (paperB & ~mask0));
                planeB[pixel + 1] = static_cast<uint16_t>((inkB & mask1) | (paperB & ~mask1));
            }
            continue;
        }

        if (borderStep == 1)
        {
            latchedBorderRGBA = borderColorRGBA;
            latchedBorderIndex = borderColor;
        }
        else if (borderColor != latchedBorderIndex && (t % tstatesPerLine) % borderStep == borderPhase)
        {
            latchedBorderRGBA = borderColorRGBA;
            latchedBorderIndex = borderColor;
        }
        // The latch holds the colour of the range: it cannot change any more, so the rest of the run is one fill
        const uint32_t count = (latchedBorderIndex == borderColor) ? std::min<uint32_t>(e.run, toTstate - t + 1u) : 1u;
        std::fill_n(out, 2u * count, latchedBorderRGBA);
        if constexpr (PlaneB)
        {
            const uint16_t border = static_cast<uint16_t>(kPlaneBRoleBorder | (latchedBorderIndex << 8));
            std::fill_n(planeB + pixel, 2u * count, border);
        }
        t += count - 1u;
    }

    _latchedPixels = pixels;
    _latchedAttributes = attributes;
    _lastLatchSymbolX = lastSymbolX;
    _lastLatchZxY = lastZxY;
    _latchedBorderColorRGBA = latchedBorderRGBA;
    _latchedBorderColorIndex = latchedBorderIndex;
}

/// Original Draw implementation (for benchmarking comparison)
/// Uses runtime division/modulo for coordinate calculation
/// @param tstate Clock time mark
void ScreenZX::DrawOriginal(uint32_t tstate)
{
    const RasterDescriptor& rasterDescriptor = rasterDescriptors[_mode];
    const uint16_t tstatesPerLine = rasterDescriptor.pixelsPerLine / 2;
    const uint32_t maxFrameTiming = tstatesPerLine * (rasterDescriptor.vSyncLines + rasterDescriptor.vBlankLines +
                                                      rasterDescriptor.fullFrameHeight);

    if (_mode != M_NUL && tstate < maxFrameTiming)
    {
        uint16_t zxX;
        uint16_t zxY;
        uint16_t destX;
        uint16_t destY;

        if (TransformTstateToFramebufferCoords(tstate, &destX, &destY))
        {
            uint32_t* framebufferARGB = (uint32_t*)((void*)(_framebuffer.memoryBuffer));
            size_t framebufferARGBSize = _framebuffer.memoryBufferSize / sizeof(uint32_t);

            if (TransformTstateToZXCoords(tstate, &zxX, &zxY))
            {
                // Render two sequential pixels
                // It is guaranteed that both pixels are within the same line and ZX-Spectrum pixel byte / attribute
                // byte
                for (uint16_t x = zxX; x <= zxX + 1; x++, destX++)
                {
                    const uint8_t symbolX = x / 8;
                    const uint8_t pixelXBit = x % 8;

                    uint8_t* zxScreen = _activeScreenMemoryOffset;
                    uint8_t pixels = *(zxScreen + _screenLineOffsets[zxY] + symbolX);
                    uint8_t attributes = *(zxScreen + _attrLineOffsets[zxY] + symbolX);
                    uint32_t colorInk = _rgbaColors[attributes];
                    uint32_t colorPaper = _rgbaFlashColors[attributes];

                    uint32_t resultingPixelColor = ((pixels << pixelXBit) & 0b1000'0000) ? colorInk : colorPaper;
                    size_t framebufferOffset = destY * rasterDescriptor.fullFrameWidth + destX;

                    if (framebufferOffset < framebufferARGBSize)
                    {
                        *(framebufferARGB + framebufferOffset) = resultingPixelColor;
                    }
                    else
                    {
                        std::string error = StringHelper::Format(
                            "Framebuffer overflow - tstate: %d, destX: %d, destY: %d", tstate, destX, destY);
                        throw std::logic_error(error);
                    }
                }
            }
            else
            {
                // Render border
                // It is guaranteed that border pixels are within the same line
                int framebufferOffset = destY * rasterDescriptor.fullFrameWidth + destX;
                uint32_t borderColor = _rgbaBorderColors[_borderColor & 0x0F];
                *(framebufferARGB + framebufferOffset) = borderColor;
                *(framebufferARGB + framebufferOffset + 1) = borderColor;
            }
        }
    }
    else
    {
        // Spare cycles set in emulation config - no draw here
    }
}

/// LUT-based Draw with ternary color selection (Phase 2 baseline for Phase 3 benchmark)
/// @deprecated Kept for benchmarking comparison only
/// @param tstate Clock time mark
void ScreenZX::DrawLUT_Ternary(uint32_t tstate)
{
    if (_mode == M_NUL || tstate >= _rasterState.maxFrameTiming || tstate >= MAX_FRAME_TSTATES)
    {
        return;
    }

    const TstateCoordLUT& lut = _tstateLUT[tstate];

    if (lut.renderType == RT_BLANK)
    {
        return;
    }

    const RasterDescriptor& rasterDescriptor = rasterDescriptors[_mode];
    uint32_t* framebufferARGB = reinterpret_cast<uint32_t*>(_framebuffer.memoryBuffer);
    const size_t framebufferOffset = lut.framebufferY * rasterDescriptor.fullFrameWidth + lut.framebufferX;

    if (lut.renderType == RT_SCREEN)
    {
        uint8_t* zxScreen = _activeScreenMemoryOffset;
        uint8_t pixels = *(zxScreen + lut.screenOffset + lut.symbolX);
        uint8_t attributes = *(zxScreen + lut.attrOffset + lut.symbolX);
        uint32_t colorInk = _rgbaColors[attributes];
        uint32_t colorPaper = _rgbaFlashColors[attributes];

        // Ternary color selection (Phase 2 version - branching)
        framebufferARGB[framebufferOffset] = ((pixels << lut.pixelXBit) & 0x80) ? colorInk : colorPaper;
        framebufferARGB[framebufferOffset + 1] = ((pixels << (lut.pixelXBit + 1)) & 0x80) ? colorInk : colorPaper;
    }
    else
    {
        uint32_t borderColor = _rgbaBorderColors[_borderColor & 0x0F];
        framebufferARGB[framebufferOffset] = borderColor;
        framebufferARGB[framebufferOffset + 1] = borderColor;
    }
}

/// region <ScreenHQ=OFF optimizations - Phase 4-5>

/// @brief Render 8 pixels at once (scalar version) - ScreenHQ=OFF only
/// Uses branch-free arithmetic to select ink/paper colors
/// @warning Breaks demo multicolor effects that modify attributes mid-scanline
void ScreenZX::DrawBatch8_Scalar(uint8_t zxY, uint8_t symbolX, uint32_t* destPtr)
{
    uint8_t* zxScreen = _activeScreenMemoryOffset;
    uint8_t pixels = *(zxScreen + _screenLineOffsets[zxY] + symbolX);
    uint8_t attributes = *(zxScreen + _attrLineOffsets[zxY] + symbolX);

    uint32_t colorInk = _rgbaColors[attributes];
    uint32_t colorPaper = _rgbaFlashColors[attributes];

    // Branch-free pixel selection using arithmetic masks
    // For each bit: mask = 0xFFFFFFFF if bit is set, 0x00000000 otherwise
    for (int i = 0; i < 8; i++)
    {
        uint32_t bit = (pixels >> (7 - i)) & 1;
        uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(bit));
        destPtr[i] = (colorInk & mask) | (colorPaper & ~mask);
    }
}

#ifdef __ARM_NEON
#include <arm_neon.h>

/// @brief Render 8 pixels at once using ARM NEON SIMD - ScreenHQ=OFF only
/// Processes 4 pixels per NEON instruction (2 instructions for 8 pixels)
/// @warning Breaks demo multicolor effects that modify attributes mid-scanline
void ScreenZX::DrawBatch8_NEON(uint8_t zxY, uint8_t symbolX, uint32_t* destPtr)
{
    uint8_t* zxScreen = _activeScreenMemoryOffset;
    uint8_t pixels = *(zxScreen + _screenLineOffsets[zxY] + symbolX);
    uint8_t attributes = *(zxScreen + _attrLineOffsets[zxY] + symbolX);

    uint32_t colorInk = _rgbaColors[attributes];
    uint32_t colorPaper = _rgbaFlashColors[attributes];

    // Broadcast colors to 4-wide vectors
    uint32x4_t vInk = vdupq_n_u32(colorInk);
    uint32x4_t vPaper = vdupq_n_u32(colorPaper);

    // Create masks for first 4 pixels (bits 7,6,5,4)
    uint32x4_t masks0 = {static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 7) & 1)),
                         static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 6) & 1)),
                         static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 5) & 1)),
                         static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 4) & 1))};

    // Create masks for last 4 pixels (bits 3,2,1,0)
    uint32x4_t masks1 = {static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 3) & 1)),
                         static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 2) & 1)),
                         static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 1) & 1)),
                         static_cast<uint32_t>(-static_cast<int32_t>((pixels >> 0) & 1))};

    // Select colors using bitwise select: vbslq selects from vInk where mask is 1, vPaper where 0
    vst1q_u32(destPtr, vbslq_u32(masks0, vInk, vPaper));
    vst1q_u32(destPtr + 4, vbslq_u32(masks1, vInk, vPaper));
}
#endif

/// @brief Render entire screen using batch 8-pixel method - ScreenHQ=OFF only
/// Iterates through all 32x192 character cells and renders 8 pixels each
/// @warning Breaks demo multicolor effects - only use when ScreenHQ feature is disabled
void ScreenZX::RenderScreen_Batch8()
{
    if (_mode == M_NUL || _framebuffer.memoryBuffer == nullptr)
    {
        return;
    }

    const RasterDescriptor& rd = rasterDescriptors[_mode];
    uint32_t* framebufferARGB = reinterpret_cast<uint32_t*>(_framebuffer.memoryBuffer);

    // Calculate screen area offset in framebuffer
    const uint32_t screenStartX = rd.screenOffsetLeft;
    const uint32_t screenStartY = rd.screenOffsetTop;

    // Render all 192 lines x 32 character columns
    for (uint8_t y = 0; y < 192; y++)
    {
        uint32_t* linePtr = framebufferARGB + (screenStartY + y) * rd.fullFrameWidth + screenStartX;

        for (uint8_t symbolX = 0; symbolX < 32; symbolX++)
        {
#ifdef __ARM_NEON
            DrawBatch8_NEON(y, symbolX, linePtr + symbolX * 8);
#else
            DrawBatch8_Scalar(y, symbolX, linePtr + symbolX * 8);
#endif
        }
    }

    // ULA snow: redraw the cells the CPU's refresh cycles marked this frame with the bytes the ULA fetched
    const UlaContention* const snow = _context->pUlaContention;
    if (snow && snow->HasSnow()) [[unlikely]]
    {
        const uint8_t* const zxScreen = _activeScreenMemoryOffset;
        for (uint8_t y = 0; y < 192; y++)
        {
            uint32_t* linePtr = framebufferARGB + (screenStartY + y) * rd.fullFrameWidth + screenStartX;
            for (uint8_t symbolX = 0; symbolX < 32; symbolX++)
            {
                uint16_t pixelOffset = static_cast<uint16_t>(_screenLineOffsets[y] + symbolX);
                uint16_t attrOffset = static_cast<uint16_t>(_attrLineOffsets[y] + symbolX);
                if (!snow->SnowOffsets(y, symbolX, pixelOffset, attrOffset))
                    continue;
                const uint8_t pixels = zxScreen[pixelOffset];
                const uint8_t attributes = zxScreen[attrOffset];
                uint32_t* const dest = linePtr + symbolX * 8;
                for (int i = 0; i < 8; i++)
                    dest[i] = ((pixels >> (7 - i)) & 1) ? _rgbaColors[attributes] : _rgbaFlashColors[attributes];
            }
        }
    }
}

/// endregion </ScreenHQ=OFF optimizations>

// =============================================================================
// SCREENHQ=OFF FRAME BATCH RENDER
// =============================================================================
// This method is called by MainLoop::OnFrameEnd() when ScreenHQ=OFF.
// It replaces ~70,000 per-t-state Draw() calls with a single batch render.
//
// PERFORMANCE: RenderScreen_Batch8 completes in ~13μs vs ~343μs for per-t-state
//              That's a 25x speedup for the screen rendering phase.
//
// TRADE-OFF: Multicolor effects that change attributes mid-scanline will break,
//            as we read attributes only once per 8-pixel character symbol.
// =============================================================================
void ScreenZX::RenderFrameBatch()
{
    // ATM extended modes and the EFF7 AlCo modes have no batch renderer -
    // RenderScreen_Batch8 assumes ZX screen geometry and fetch and would
    // paint garbage over the framebuffer. Run the per-t-state renderer
    // across the whole frame instead so ScreenHQ=OFF still produces correct
    // output (DrawRange dispatches to the family renderer).
    if (_mode == M_ATM16 || _mode == M_ATMHR || _mode == M_ATMTX || _mode == M_ATMTL ||
        _mode == M_P16 || _mode == M_PMC || _mode == M_PROFIHR || _mode == M_GMX || _paperHidden)
    {
        if (_framebuffer.memoryBuffer == nullptr)
            return;

        uint32_t frameTstates = _rasterState.configFrameDuration != 0 ? _rasterState.configFrameDuration
                                                                      : _rasterState.maxFrameTiming;
        if (frameTstates > MAX_FRAME_TSTATES)
            frameTstates = MAX_FRAME_TSTATES;
        DrawRange(0, frameTstates - 1);
        return;
    }

    RenderScreen_Batch8();
}

/// endregion </Screen class methods override>

/// region <Snapshot helpers>

/// @brief Main FillBorderWithColor - uses optimized version by default
void ScreenZX::FillBorderWithColor(uint8_t color)
{
    FillBorderWithColor_Optimized(color);
}

/// @brief Original implementation - pixel-by-pixel loops (for benchmarking)
void ScreenZX::FillBorderWithColor_Original(uint8_t color)
{
    // Get RGBA color from palette by index
    const uint32_t borderColor = _rgbaBorderColors[color & 0x0F];

    uint32_t* framebufferARGB = static_cast<uint32_t*>(static_cast<void*>(_framebuffer.memoryBuffer));
    [[maybe_unused]] const size_t framebufferARGBSizePixels = _framebuffer.memoryBufferSize / sizeof(uint32_t);

    VideoModeEnum mode = GetVideoMode();
    const RasterDescriptor& rasterDescriptor = rasterDescriptors[mode];
    const uint16_t width = rasterDescriptor.fullFrameWidth;
    const uint16_t height = rasterDescriptor.fullFrameHeight;
    const uint16_t topBorderHeight = rasterDescriptor.screenOffsetTop;
    const uint16_t leftBorderWidth = rasterDescriptor.screenOffsetLeft;
    const uint16_t rightBorderOffset = rasterDescriptor.screenOffsetLeft + rasterDescriptor.screenWidth;
    const uint16_t bottomBottomOffset = rasterDescriptor.screenOffsetTop + rasterDescriptor.screenHeight;

    /// region <Top border>
    for (uint16_t x = 0; x < width; x++)
    {
        for (uint16_t y = 0; y < topBorderHeight; y++)
        {
            *(framebufferARGB + y * width + x) = borderColor;
        }
    }
    /// endregion </Top border>

    /// region <Left border>
    for (uint16_t x = 0; x < leftBorderWidth; x++)
    {
        for (uint16_t y = 0; y < height; y++)
        {
            *(framebufferARGB + y * width + x) = borderColor;
        }
    }
    /// endregion </Left border>

    /// region <Right border>
    for (uint16_t x = rightBorderOffset; x < width; x++)
    {
        for (uint16_t y = 0; y < height; y++)
        {
            *(framebufferARGB + y * width + x) = borderColor;
        }
    }
    /// endregion </Right border>

    /// region <Bottom border>
    for (uint16_t x = 0; x < width; x++)
    {
        for (uint16_t y = bottomBottomOffset; y < height; y++)
        {
            *(framebufferARGB + y * width + x) = borderColor;
        }
    }
    /// endregion </Bottom border>

    // Allow ULA to use the same color (if not re-defined by next OUT(#FE))
    SetBorderColor(color);
}

/// @brief Optimized implementation - row-based std::fill_n (5-8x faster)
void ScreenZX::FillBorderWithColor_Optimized(uint8_t color)
{
    const uint32_t borderColor = _rgbaBorderColors[color & 0x0F];
    uint32_t* fb = reinterpret_cast<uint32_t*>(_framebuffer.memoryBuffer);

    if (fb == nullptr)
        return;

    VideoModeEnum mode = GetVideoMode();
    const RasterDescriptor& rd = rasterDescriptors[mode];
    const uint16_t width = rd.fullFrameWidth;
    const uint16_t screenTop = rd.screenOffsetTop;
    const uint16_t screenBottom = rd.screenOffsetTop + rd.screenHeight;
    const uint16_t screenLeft = rd.screenOffsetLeft;
    const uint16_t screenRight = rd.screenOffsetLeft + rd.screenWidth;
    const uint16_t rightBorderWidth = width - screenRight;

    // Top border: fill entire rows at once
    std::fill_n(fb, width * screenTop, borderColor);

    // Middle section: left and right borders per row (screen area stays untouched)
    for (uint16_t y = screenTop; y < screenBottom; y++)
    {
        uint32_t* row = fb + y * width;
        std::fill_n(row, screenLeft, borderColor);                      // Left border
        std::fill_n(row + screenRight, rightBorderWidth, borderColor);  // Right border
    }

    // Bottom border: fill entire rows at once
    std::fill_n(fb + screenBottom * width, width * (rd.fullFrameHeight - screenBottom), borderColor);

    SetBorderColor(color);
}

/// @brief Main RenderOnlyMainScreen - uses optimized version by default
void ScreenZX::RenderOnlyMainScreen()
{
    RenderOnlyMainScreen_Optimized();
}

/// @brief Original implementation - per-pixel with offset calculation (for benchmarking)
void ScreenZX::RenderOnlyMainScreen_Original()
{
    Memory& memory = *_context->pMemory;
    uint8_t* bank5Base = memory.RAMPageAddress(5);
    uint8_t* bank7Base = memory.RAMPageAddress(7);
    const RasterDescriptor& rasterDescriptor = rasterDescriptors[_mode];

    // Validate required mode(s) set and framebuffer allocated
    if (rasterDescriptor.screenWidth == 0 || rasterDescriptor.screenHeight == 0 ||
        _framebuffer.memoryBuffer == nullptr || _framebuffer.memoryBufferSize == 0)
        return;

    // Get host memory address for selected ZX-Spectrum screen (Bank 5 for Normal and Bank 7 for Shadow screen modes)
    uint8_t* zxScreen = _activeScreenMemoryOffset;
    [[maybe_unused]] uint8_t ramPage = static_cast<uint8_t>(memory.GetRAMPageFromAddress(zxScreen));
    if (zxScreen != bank5Base && zxScreen != bank7Base)
    {
        MLOGERROR(
            "ScreenZX::RenderOnlyMainScreen - Unknown screen memory is selected 0x%08x. Bank 5: 0x%08x; Bank 7: 0x%08x",
            zxScreen, bank5Base, bank7Base);
        throw std::logic_error("Invalid screen memory");
    }

    // Get Framebuffer
    uint32_t* framebuffer = reinterpret_cast<uint32_t*>(_framebuffer.memoryBuffer);
    size_t size = _framebuffer.memoryBuffer ? _framebuffer.memoryBufferSize : 0;  // the machine's raster
    int offset = 0;

    // Render ZX-Spectrum screen to framebuffer
    if (framebuffer && size > 0)
    {
        for (int y = 0; y < rasterDescriptor.screenHeight; y++)
        {
            for (int x = 0; x < rasterDescriptor.screenWidth / 8; x++)
            {
                uint8_t pixels = *(zxScreen + _screenLineOffsets[y] + x);
                uint8_t attributes = *(zxScreen + _attrLineOffsets[y] + x);
                uint32_t colorInk = _rgbaColors[attributes];
                uint32_t colorPaper = _rgbaFlashColors[attributes];

                for (int destX = 0; destX < 8; destX++)
                {
                    offset = (rasterDescriptor.screenOffsetTop + y) * rasterDescriptor.fullFrameWidth +
                             (rasterDescriptor.screenOffsetLeft + x * 8 + destX);
                    if (offset < (int)(size / sizeof(uint32_t)))
                    {
                        // Write RGBA pixel to framebuffer with x,y coordinates and calculated color
                        *(framebuffer + offset) = ((pixels << destX) & 0b10000000) ? colorInk : colorPaper;
                    }
                    else
                    {
                        MLOGWARNING(
                            "RenderOnlyMainScreen: offset calculated is out of range for the framebuffer. FB: %lx, "
                            "size: %d, offset: %d",
                            framebuffer, size, offset);
                        throw std::logic_error("Framebuffer invalid offset");
                    }
                }
            }
        }
    }
}

/// @brief Optimized implementation - reuses RenderScreen_Batch8 with SIMD (5-8x faster)
void ScreenZX::RenderOnlyMainScreen_Optimized()
{
    // Validate framebuffer
    if (_mode == M_NUL || _framebuffer.memoryBuffer == nullptr)
        return;

    // Reuse the optimized batch renderer (already has NEON support)
    RenderScreen_Batch8();
}

/// endregion </Snapshot helpers>

/// region <Debug Info>
std::string ScreenZX::DumpRenderForTState(uint32_t tstate)
{
    std::string result;
    std::stringstream ss;

    CONFIG& config = _context->config;

    const uint32_t configFrameDuration = config.frame;
    const RasterDescriptor& rasterDescriptor = rasterDescriptors[_mode];
    const uint16_t tstatesPerLine = rasterDescriptor.pixelsPerLine / 2;
    const uint32_t maxFrameTiming = tstatesPerLine * (rasterDescriptor.vSyncLines + rasterDescriptor.vBlankLines +
                                                      rasterDescriptor.fullFrameHeight);
    const uint8_t line = tstate / tstatesPerLine;
    const uint8_t column = tstate % tstatesPerLine;

    RenderTypeEnum lineType = GetLineRenderTypeByTiming(tstate);
    // Clamp to array bounds (column is uint8_t so always < MAX_HEIGHT=320, but guard for safety)
    RenderTypeEnum posType = _screenLineRenderers[column];
    std::string lineTypeName = GetRenderTypeName(lineType);
    std::string posTypeName = GetRenderTypeName(posType);

    ss << StringHelper::Format("T-State: %05d", tstate) << std::endl;
    ss << StringHelper::Format("config.frame: %05d raster: %05d", configFrameDuration, maxFrameTiming) << std::endl;
    ss << StringHelper::Format("line:     %03d      column:  %03d", line, column) << std::endl;
    ss << StringHelper::Format("linetype: %s    coltype: %s", lineTypeName.c_str(), posTypeName.c_str()) << std::endl;
    ss << StringHelper::Format("");
    ss << StringHelper::Format("");

    result = ss.str();

    return result;
}
/// endregion </Debug Info>
