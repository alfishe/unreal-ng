#pragma once
#include "emulator/video/displaygeometry.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <vector>

#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"
#include "emulator/video/frameclock.h"
#include "emulator/video/map/videowritelog.h"
#include "emulator/video/screenmemoryspan.h"
#include "emulator/video/temporaleffects.h"
#include "stdafx.h"

class Z80;
struct ScreenDigestSurface;

/// region <Constants>

// Video framebuffer and rendering related
#define MAX_WIDTH_P (64 * 2)
#define MAX_WIDTH 512
#define MAX_HEIGHT 320
#define MAX_BUFFERS 8

#define VID_TACTS 224   // CPU ticks per PAL video scan line (@3.5MHz)
#define VID_LINES 320   // Full-screen height in lines for standard ZX-Spectrum
#define VID_WIDTH 448   // Full-screen width for standard ZX-Spectrum
#define VID_HEIGHT 320  // Full-screen height in pixels (same as in scan lines)

/// endregion </Constants>

/// region <Enumerations>

enum SpectrumScreenEnum : uint8_t
{
    SCREEN_NORMAL = 0,
    SCREEN_SHADOW = 1
};

enum VideoModeEnum : uint8_t
{
    M_NUL = 0,       // Non-existing mode / headless
    M_ZX48,          // Sinclair ZX-Spectrum 48k
    M_ZX128,         // Sinclair ZX-Spectrum 128k / +2 / +3
    M_PENTAGON128K,  // Pentagon 128k timings
    M_PMC,           // Pentagon Multicolor
    M_P16,           // Pentagon 16c
    M_P384,          // Pentagon 384x304
    M_PHR,           // Pentagon HiRes

    M_TIMEX,  // Timex with 32 x 192 attributes (2 colors per line)

    M_TS16,   // TS 16c
    M_TS256,  // TS 256c
    M_TSTX,   // TS Text
    M_ATM16,  // ATM 16c
    M_ATMHR,  // ATM HiRes
    M_ATMTX,  // ATM Text
    M_ATMTL,  // ATM Text Linear
    M_PROFI,  // Profi
    M_GMX,    // GMX

    M_BRD,  // Border only

    M_SCORPION,  // Scorpion ZS-256 (Sinclair-matching 312-line x 224T raster)

    M_PROFIHR,  // Profi 512x240 hi-res (DFFD.7): standard 312-line x 224T beam, 4 px/T in the paper window

    M_TSZX,  // TS ZX mode (TS-Conf's ZX-layout graphics in its own raster and palette)

    M_SPRINTER,  // Sprinter Sp2000: per-square modes from the video RAM mode table (ScreenSprinter)

    M_NEXT,  // ZX Spectrum Next: layers composed per line into 640x256 (ScreenNext); the beam follows the ZX family of NR #03

    M_MAX
};

enum RasterModeEnum
{
    R_256_192 = 0,  // Sinclair
    R_320_200 = 1,  // ATM, TS
    R_320_240 = 2,  // TS
    R_360_288 = 3,  // TS
    R_384_304 = 4,  // AlCo
    R_512_240 = 5,  // Profi
    R_736_288 = 6,  // Sprinter (640x256 at 14 MHz + 48 / 16 pixels of border, MAME's visible area)

    R_MAX
};

enum RenderTypeEnum : uint8_t
{
    RT_BLANK = 0,  // Invisible area (VBlank, HSync, etc.)
    RT_BORDER,     // Top/Bottom/Left/Right border
    RT_SCREEN      // Screen area
};

enum ZXColorEnum : uint8_t
{
    COLOR_BLACK = 0,
    COLOR_BLUE,
    COLOR_RED,
    COLOR_MAGENTA,
    COLOR_GREEN,
    COLOR_CYAN,
    COLOR_YELLOW,
    COLOR_WHITE,
    COLOR_BRIGHT_BLACK,
    COLOR_BRIGHT_BLUE,
    COLOR_BRIGHT_RED,
    COLOR_BRIGHT_MAGENTA,
    COLOR_BRIGHT_GREEN,
    COLOR_BRIGHT_CYAN,
    COLOR_BRIGHT_YELLOW,
    COLOR_BRIGHT_WHITE,
};

/// endregion </Enumerations>

/// region <Structures>

struct RASTER
{
    RasterModeEnum num;
    uint32_t u_brd;  // first pixel line
    uint32_t d_brd;  // first lower border line
    uint32_t l_brd;  // first pixel tact
    uint32_t r_brd;  // first right border tact
};

struct VideoControl
{
    uint32_t clut[256];       // palette LUT in truecolor: ZX defaults in 0-15 (read by the ATM drawers and their tests)
    RASTER raster;            // raster parameters
    VideoModeEnum mode;       // renderer mode
    VideoModeEnum mode_next;  // renderer mode, delayed to the start of the line
    uint32_t t_next;          // next tact to be rendered
    uint32_t vptr;            // address in videobuffer
    uint32_t xctr;            // videocontroller X counter
    uint32_t yctr;            // videocontroller absolute Y counter (used for TS)
    uint32_t ygctr;           // videocontroller graphics Y counter (used for graphics)
    uint32_t buf;             // active video buffer
    uint32_t flash;           // flash counter
    uint16_t line;            // current rendered line
    uint16_t line_pos;        // current rendered position in line
};

///
///
/// Note: Each t-state ULA renders 2 pixels. All pixel dimensions are translated to t-states by dividing by 2
//        i.e. Pixel width 256 = 128 t-states.
struct RasterDescriptor
{
    uint16_t fullFrameWidth;
    uint16_t fullFrameHeight;

    uint16_t screenWidth;
    uint16_t screenHeight;

    uint16_t screenOffsetLeft;
    uint16_t screenOffsetTop;

    uint16_t pixelsPerLine;

    uint16_t hSyncPixels;
    uint16_t hBlankPixels;
    uint16_t vSyncLines;
    uint16_t vBlankLines;
};

///
/// Calculated from RasterDescriptor runtime values.
/// Should be refreshed after changing raster / screen mode
///
struct RasterState
{
    /// region <Config values>
    uint32_t configFrameDuration;  // Full frame duration between two INTs (in t-states). Can be any but longer than
                                   // raster-defined frame duration
    /// endregion </Config values>

    /// region <Frame timings>

    const uint8_t pixelsPerTState = 2;  // Fixed value

    uint16_t pixelsPerLine;
    uint16_t tstatesPerLine;
    uint32_t maxFrameTiming;

    /// endregion </Frame timings>

    /// region <Vertical timings>

    // Invisible blank area on top
    uint32_t blankAreaStart;
    uint32_t blankAreaEnd;

    // Top border
    uint32_t topBorderAreaStart;
    uint32_t topBorderAreaEnd;

    // Screen + side borders
    uint32_t screenAreaStart;
    uint32_t screenAreaEnd;

    // Bottom border
    uint32_t bottomBorderAreaStart;
    uint32_t bottomBorderAreaEnd;

    /// endregion </Vertical timings>

    /// region <Horizontal timings>
    // T-states within a line, renderer origin: T 0 is the first left-border T,
    // horizontal blank/sync is at the END of the line (ZX: T 176..223)

    uint8_t leftBorderAreaStart;
    uint8_t leftBorderAreaEnd;

    uint8_t screenLineAreaStart;
    uint8_t screenLineAreaEnd;

    uint8_t rightBorderAreaStart;
    uint8_t rightBorderAreaEnd;

    uint8_t blankLineAreaStart;
    uint8_t blankLineAreaEnd;

    uint8_t paperDotsPerT = 2;  // pixels drawn per T inside the paper window (4 for 640/512-wide modes)

    /// endregion </Horizontal timings>

    /// region <Model-specific ULA behavior>

    // Border color update granularity in t-states.
    // Pentagon: updates every 1 t-state (immediate)
    // ZX-48K/128K: updates every 4 t-states (latched at 8-HC boundaries)
    uint8_t borderUpdateTStates = 1;

    // Whether ULA memory contention is active for this model.
    // Pentagon: no contention. ZX-48K/128K: contention on 0x4000-0x7FFF.
    bool contentionEnabled = false;

    // Video controller fetch architecture type.
    // Controls floating bus phase behavior (8T Ferranti vs 4T discrete).
    // Pentagon/Scorpion: discrete logic (continuous fetch, no shift gaps).
    // ZX-48K/128K: Ferranti ULA (8T pipeline with shift phases).
    uint8_t fetchType = 0;  // UlaFetchType enum value

    /// endregion </Model-specific ULA behavior>
};

/// Horizontal beam geometry of a video mode, in T-states from the start of
/// the left border (the renderer's line origin)
struct LineGeometry
{
    uint16_t paperStartT;    // first T of the mode's display window
    uint16_t paperTCount;    // T-states the display window spans
    uint16_t visibleTCount;  // left border + window + right border; blanking follows
    uint8_t paperDotsPerT;   // pixels per T inside the window
};

/// Picture format of a video mode (Screen::GetVideoModeInfo). Zero / nullptr
/// fields do not apply to the mode.
struct VideoModeInfo
{
    const char* colorDepth = "";
    uint16_t colors = 0;
    uint8_t bpp = 0;                    // bits per pixel of the bitmap; 0 for text / per-line attribute modes
    const char* attributeSize = nullptr;
    uint8_t textColumns = 0;
    uint8_t textRows = 0;
    uint8_t planes = 0;
    uint32_t pixelDataBytes = 0;
    uint32_t attributeBytes = 0;
    uint32_t totalBytes = 0;
};

/// Screen state as every automation module reports it (Screen::DescribeScreenState)
struct ScreenState
{
    MEM_MODEL model = MM_PENTAGON;
    VideoModeEnum mode = M_NUL;
    std::string videoMode;               // Screen::GetVideoModeName
    std::string videoModeBrief;          // a few words for a status bar (machines whose picture mixes modes: Sprinter); empty = videoMode
    uint16_t width = 0, height = 0;      // mode picture size
    VideoModeInfo format;
    uint8_t borderColor = 0;
    bool shadowScreenCapable = false;    // 7FFD bit 3 selects a second screen
    uint8_t activeScreen = 0;            // 0 = normal (page 5), 1 = shadow (page 7)
    uint16_t activeRamPage = 5;          // video page selected by 7FFD bit 3
    std::vector<uint16_t> activeRamPages;  // every page the mode reads
    bool contention = false;             // Sinclair ULA memory contention active
    bool flashInverted = false;          // FLASH phase (toggles every 16 frames)
    uint8_t framesUntilFlashToggle = 16;
    uint8_t p7FFD = 0, pEFF7 = 0, pDFFD = 0, pFF77 = 0;
    uint8_t aFE = 0;                     // ATM 4.50 #FE address latch (video mode in bits 6-5)
};

/// Beam position described in the active mode's geometry (Screen::DescribeBeam).
/// Line origin as the renderer: T 0 = first left-border T.
struct BeamPosition
{
    bool valid = false;
    uint32_t tInFrame = 0;
    uint32_t line = 0;
    uint32_t tInLine = 0;
    uint32_t beamX = 0;                           // dots (2 per T) from the line origin
    const char* verticalZone = "beyond_raster";   // vsync, vblank, top_border, screen, bottom_border
    const char* horizontalZone = "-";             // left_border, paper, right_border, hblank (screen rows only)
    const char* zone = "beyond_raster";           // paper / border / hblank, or the vertical zone
    bool inVisibleArea = false;
    bool inPaper = false;
    uint32_t paperX = 0, paperXEnd = 0, paperY = 0;  // mode pixels under the beam (valid when inPaper)
};

struct FramebufferDescriptor
{
    VideoModeEnum videoMode = M_NUL;

    uint16_t width = 0;
    uint16_t height = 0;

    uint8_t* memoryBuffer = nullptr;
    size_t memoryBufferSize = 0;
};

/// A rectangle inside a frame, in frame pixels
struct PictureRect
{
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    bool operator==(const PictureRect&) const = default;
};

/// Where a frame comes from
enum class FrameSource : uint8_t
{
    Native,    ///< the machine's own renderer
    External,  ///< a video card's picture (the FT812 of the TS-Conf VDAC2 card)
    Composed,  ///< a group's composed picture: the ZX-Poly display frame (2x, the four modules' paper)
};

/// What a consumer needs to know about a frame to use its pixels: its size and where the
/// working picture (the paper of a Spectrum, the graphics window of a TS-Conf, the whole picture of
/// an external card) sits inside it. Latched together with the pixels, so the two always agree
/// (docs/inprogress/2026-10-03-screenshotter/design.md). Pixels are RGBA8888, `stride` bytes per line
struct PictureGeometry
{
    uint16_t width = 0;
    uint16_t height = 0;
    uint32_t stride = 0;
    PictureRect screenWindow;  ///< the working picture; the whole frame when the frame has no border
    /// Where the layers actually draw: the working picture cut down to what the enabled layers' clip windows leave
    /// (a ZX Next game that clips its layers to 240x176 inside the 256x192 paper). Empty = no finer window than
    /// screenWindow. Read it through PictureView::Source, never directly
    PictureRect contentWindow;
    VideoModeEnum videoMode = M_NUL;
    FrameSource source = FrameSource::Native;
    uint64_t frameNumber = 0;  ///< emulated frame the pixels belong to
    // Only a live snapshot of a stopped machine (Screen::SnapshotLive): where the beam stood
    bool partial = false;      ///< the frame is half drawn: the beam is inside it and the raster is drawn per T-state
    int32_t beamLine = -1;     ///< raster line of the beam, -1 when not known
    int32_t beamTstate = -1;   ///< frame T-state of the beam, -1 when not known
};

/// The same picture from the same pixels: every field but the frame number (which differs from frame to frame by
/// nature). A window keeps the picture on screen for a new frame of the same content version and geometry
inline bool SamePicture(const PictureGeometry& a, const PictureGeometry& b)
{
    return a.width == b.width && a.height == b.height && a.stride == b.stride && a.screenWindow == b.screenWindow &&
           a.contentWindow == b.contentWindow && a.videoMode == b.videoMode && a.source == b.source &&
           a.partial == b.partial && a.beamLine == b.beamLine && a.beamTstate == b.beamTstate;
}

/// One presented frame: pixels and geometry taken together, under one lock
struct FrameSnapshot
{
    std::vector<uint8_t> pixels;
    PictureGeometry geometry;
};

/// A frame served by time (Screen::CopyFrameAt / CopyNextFrame): which one, when it should be on screen, and the
/// one after it (frame presenter design, docs/inprogress/2026-10-26-frame-presenter, section 3)
struct PresentFrameInfo
{
    uint64_t serial = 0;       ///< the frame's latch serial (never reused)
    int64_t targetNs = 0;      ///< steady-clock time the frame should reach the screen
    int64_t latchNs = 0;       ///< steady-clock time it was latched
    FrameClockSource source = FrameClockSource::None;
    int64_t periodNs = 0;      ///< the machine frame's nominal period (0: not timed yet)
    PictureGeometry geometry;
    /// CopyFrameAt: every frame's target is after the time asked for (start up): the oldest one is served
    bool early = false;
    /// Low-latency video (feature `lowlatency`): the frame goes to the screen at once, not on a refresh asked for a
    /// presenter's lead ahead; the window draws no smooth motion (it waits for the next frame)
    bool atOnce = false;
    /// CopyFrameAt: the frame after this one, if latched and timed; blend = where the time asked for lies
    /// between the two targets (0 = this frame, 1 = the next one; 0 without a next frame)
    uint64_t nextSerial = 0;
    int64_t nextTargetNs = 0;
    float blend = 0.0f;
    /// The version of the frame's pixels: every write into its slot (the latch, the temporal effect's output) makes
    /// another one, unique across screens, except a latch whose pixels equal the frame latched before byte for byte
    /// (a static picture): it keeps that frame's version. Equal versions are equal pixels, so a window holding it
    /// neither uploads nor presents the frame again (the geometry comes with each frame and is compared apart).
    /// CopyFrameAt takes it on the way in as the version the caller's buffer holds, and copies only another one
    uint64_t content = 0;
    bool copied = false;  ///< the pixels were copied (CopyFrameAt: not when the caller held the version already)
};

/// How the frames' times came out (Screen::GetPresentTimingStats), for the present report
struct PresentTimingStats
{
    FrameClockSource source = FrameClockSource::None;  ///< the clock of the frame timed last
    uint64_t carried = 0;      ///< steps of the clock carried and paid back slowly (a device came or went, an underrun)
    uint64_t cuts = 0;         ///< breaks of the frame sequence (a pause, a seek, a stall, turbo)
    int64_t carryNs = 0;       ///< the carry now
    /// The frame timed last: its sound comes later than the present slots hold it (a long audio path, a large
    /// lip-sync trim), so it is due at maxDelayNs after its frame end, ahead of its sound
    bool delayClamped = false;
    uint64_t clampedFrames = 0;
    int64_t maxDelayNs = 0;    ///< the longest delay the slots hold, at the frame timed last's period
    uint64_t early = 0;        ///< CopyFrameAt calls that found no frame due yet (start up)
};

/// What the emulation thread knows about the frame just ended, after its sound was delivered
/// (Screen::StampPresentTiming)
struct FrameStampInput
{
    int64_t nowNs = 0;
    int64_t periodNs = 0;               ///< the machine frame's period
    bool haveAudio = false;
    uint64_t audioEndStreamFrame = 0;   ///< where the frame's sound ends in the audio ring's stream
    uint32_t audioFramesPerFrame = 0;   ///< device frames of one machine frame
    bool haveEmulated = false;
    int64_t emulatedEndNs = 0;          ///< the frame's end on the emulated clock (MainLoop's deadline)
};

/// Display viewport configuration for cropping framebuffer to display
/// Used with M_P384 overscan mode to allow symmetric display output
struct DisplayViewport
{
    uint16_t cropLeft = 0;    // Pixels to crop from left
    uint16_t cropRight = 0;   // Pixels to crop from right
    uint16_t cropTop = 0;     // Lines to crop from top
    uint16_t cropBottom = 0;  // Lines to crop from bottom

    /// Get resulting display width after cropping
    uint16_t GetDisplayWidth(uint16_t framebufferWidth) const
    {
        return framebufferWidth - cropLeft - cropRight;
    }

    /// Get resulting display height after cropping
    uint16_t GetDisplayHeight(uint16_t framebufferHeight) const
    {
        return framebufferHeight - cropTop - cropBottom;
    }
};

/// Preset viewports for M_P384 overscan mode
/// M_P384 framebuffer layout (the paper is at (48, 64), measured by FrameGeometry_Test):
///   Left border: 48px, Paper: 256px, Right border: 80px = 384px total
///   Top border: 64px, Paper: 192px, Bottom border: 48px = 304px total
/// Extra border vs Pentagon (352x288): 32 pixels on the right, 16 lines on top
namespace ViewportPresets
{
    // Raster descriptor values
    static constexpr uint16_t SCREEN_OFFSET_LEFT = 48;   // Paper starts at x=48
    static constexpr uint16_t SCREEN_OFFSET_TOP = 64;    // Paper starts at y=64
    static constexpr uint16_t SCREEN_WIDTH = 256;
    static constexpr uint16_t SCREEN_HEIGHT = 192;
    static constexpr uint16_t P384_WIDTH = 384;
    static constexpr uint16_t P384_HEIGHT = 304;
    static constexpr uint16_t PENTAGON_WIDTH = 352;
    static constexpr uint16_t PENTAGON_HEIGHT = 288;

    // Derived: right/bottom borders
    static constexpr uint16_t RIGHT_BORDER = P384_WIDTH - SCREEN_OFFSET_LEFT - SCREEN_WIDTH;   // 80
    static constexpr uint16_t BOTTOM_BORDER = P384_HEIGHT - SCREEN_OFFSET_TOP - SCREEN_HEIGHT; // 48

    // Full overscan (384x304) - show everything including extra border areas
    constexpr DisplayViewport FULL_OVERSCAN = {0, 0, 0, 0};

    // Symmetric horizontal (352x304) - crop right border to match left (48px each)
    constexpr DisplayViewport SYMMETRIC_HORIZONTAL = {
        0,
        static_cast<uint16_t>(RIGHT_BORDER - SCREEN_OFFSET_LEFT),  // 80 - 48 = 32
        0, 0
    };

    // Standard (352x288) - match standard Pentagon display (48px borders all around)
    constexpr DisplayViewport STANDARD = {
        0,
        static_cast<uint16_t>(RIGHT_BORDER - SCREEN_OFFSET_LEFT),  // 32
        static_cast<uint16_t>(SCREEN_OFFSET_TOP - 48),             // 64 - 48 = 16
        static_cast<uint16_t>(BOTTOM_BORDER - 48)                  // 48 - 48 = 0
    };

    // Screen only (256x192) - paper area only
    constexpr DisplayViewport SCREEN_ONLY = {
        SCREEN_OFFSET_LEFT,  // 48
        RIGHT_BORDER,        // 80
        SCREEN_OFFSET_TOP,   // 56
        BOTTOM_BORDER        // 56
    };
}

/// endregion </Structures>

// ULA+ color models:
//
// val  red/grn     blue1       blue2
// 0    00000000    00000000    00000000
// 1    00100100
// 2    01001001
// 3    01101101    01101101    01101101
// 4    10010010                10010010
// 5    10110110    10110110
// 6    11011011
// 7    11111111    11111111    11111111

// ULA+ palette cell select:
// bit5 - FLASH
// bit4 - BRIGHT
// bit3 - 0 - INK / 1 - PAPER
// bits0..2 - INK / PAPER

// Extract colors
#define col_def(a) (((a) << 5) | ((a) << 2) | ((a) >> 1))
#define col_r(a) (col_def(a) << 16)
#define col_g(a) (col_def(a) << 8)
#define col_b(a) (col_def(a))

typedef void (Screen::*DrawCallback)(uint32_t n);

class Screen
{
    /// region <ModuleLogger definitions for Module/Submodule>
public:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_VIDEO;
    const uint16_t _SUBMODULE = PlatformVideoSubmodulesEnum::SUBMODULE_VIDEO_GENERIC;
    /// endregion </ModuleLogger definitions for Module/Submodule>

public:
    static constexpr uint32_t rb2_offs = MAX_HEIGHT * MAX_WIDTH_P;
    static constexpr uint32_t sizeof_rbuf = rb2_offs * (MAX_BUFFERS + 2);
    static constexpr uint32_t sizeof_vbuf = VID_HEIGHT * VID_WIDTH * 2;

#ifdef CACHE_ALIGNED
    CACHE_ALIGNED uint8_t rbuf[sizeof_rbuf];
    CACHE_ALIGNED uint32_t vbuf[2][sizeof_vbuf];
#else
    uint8_t rbuf[sizeof_rbuf];
    uint32_t vbuf[2][sizeof_vbuf];
#endif

    // Video raster mode descriptors
    const RASTER raster[R_MAX] = {
        {R_256_192, 80, 272, 70, 70 + 128},  // Genuine ZX-Spectrum screen
        //{ R_256_192, 80, 272, 58, 186 },
        {R_320_200, 76, 276, 54, 214},
        {R_320_240, 56, 296, 54, 214},
        {R_360_288, 32, 320, 44, 224},
        {R_384_304, 16, 320, 32, 224},
        {R_512_240, 56, 296, 70, 198},
        {R_736_288, 16, 272, 12, 172},  // Sprinter: T 0 / line 0 = the first visible pixel (ScreenSprinter)
    };

    /// Raster descriptors for each video mode
    /// All values are in pixel units!
    //    uint16_t fullFrameWidth;
    //    uint16_t fullFrameHeight;
    //
    //    uint16_t screenWidth;
    //    uint16_t screenHeight;
    //
    //    uint16_t screenOffsetLeft;
    //    uint16_t screenOffsetTop;
    //
    //    uint16_t pixelsPerLine;
    //
    //    uint16_t hSyncPixels;
    //    uint16_t hBlankPixels;
    //    uint16_t vSyncLines;
    //    uint16_t vBlankLines;
    /// GetTimingDescriptor's ATM450 variant (a copy of the mode's descriptor with the shorter
    /// vertical blank), rebuilt on every call
    mutable RasterDescriptor _atm450Timing{};

    /// The generic rows of every mode; rasterDescriptors starts as a copy
    static constexpr RasterDescriptor kGenericRasterDescriptors[M_MAX] = {
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},                  // M_NUL
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 8, 16},   // M_ZX48k
        {352, 288, 256, 192, 48, 48, 456, 64, 32, 8, 15},   // M_ZX128 (311 lines: 228*311=70908)
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 16, 16},  // M_PENTAGON128K
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 16, 16},  // M_PMC
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 16, 16},  // M_P16
        // M_P384: Pentagon Overscan - larger framebuffer with same timing as Pentagon
        // Timing must be IDENTICAL to M_PENTAGON128K for correct border effects
        // Only fullFrameWidth/Height differ for larger framebuffer allocation
        // Screen position (48,64): the frame starts 16 lines earlier than Pentagon's (inside what is vBlank
        // there), so the paper sits 16 lines lower in the buffer; 32 more pixels on the right, none at the left.
        // The beam timing (GetTimingDescriptor) stays the Pentagon row. Frame: 16 vSync + 16 vBlank + 288
        // visible = 320 lines, same 71680 T-states. Measured against both renderers (FrameGeometry_Test)
        {384, 304, 256, 192, 48, 64, 448, 64, 32, 16, 16},   // M_P384 (Pentagon 384x304 overscan)
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 16, 16},  // M_PHR
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 8, 16},   // M_TIMEX
        // TS-Conf modes (ScreenTSConf; TSConf hardware-spec §4.1): one geometry for every
        // mode - the 360x288 visible dots (dots 88-447, lines 32-319 of the 448-dot x
        // 320-line raster) stored at 2 px per dot (TXT pixels are 14 MHz). The
        // graphics window inside it follows V_CONFIG's geometry, the rest is border.
        // 32 blank lines + 288 visible = 320 lines x 224 T = 71680 T
        {720, 288, 720, 288, 0, 0, 448, 64, 24, 16, 16},  // M_TS16
        {720, 288, 720, 288, 0, 0, 448, 64, 24, 16, 16},  // M_TS256
        {720, 288, 720, 288, 0, 0, 448, 64, 24, 16, 16},  // M_TSTX
        // ATM modes: ZX-compatible 312-line PAL timing at base clock
        // Beam: 448 pixels/line = 224 T-states; 16 vSync + 8 vBlank + 288 visible = 312 lines
        // maxFrameTiming = 224 x 312 = 69888 = config.frame (synchronized)
        // 200-line screen vertically centered (44-line top/bottom border, like the
        // reference renderer's (scy-200)/2 centering in dxr_atm0.cpp).
        // NO side border: cross-checked against 3 independent ZXMAK2 renderer
        // classes (Atm320Renderer/Atm640Renderer/AtmTxtRenderer CreateParams,
        // all c_ulaBorderLeftT=c_ulaBorderRightT=0) - ATM extended modes are
        // edge-to-edge horizontally, fullFrameWidth == screenWidth. Only
        // top/bottom border exists. pixelsPerLine stays the ZX-compatible beam
        // timing (448 px/224T); fullFrameWidth is storage, now equal to the
        // active picture width with zero side margin.
        {320, 288, 320, 200, 0, 44, 448, 64, 32, 16, 8},  // M_ATM16 (EGA 16-color)
        {640, 288, 640, 200, 0, 44, 448, 64, 32, 16, 8},  // M_ATMHR (HW Multicolor 640x200)
        {640, 288, 640, 200, 0, 44, 448, 64, 32, 16, 8},  // M_ATMTX (Text 80x25, 640x200)
        {640, 288, 640, 200, 0, 44, 448, 64, 32, 16, 8},  // M_ATMTL (ZX-Evo Text Linear 80x25, 640x200 - same geometry as TX)
        // M_PROFI: standard Profi mode, both boards. 312 raster lines x 224T; the frame length and the INT
        // position come from the board's sync PROM ([PROFI] SyncProm, ports/models/profiboard.h). A 320-line
        // PROM (71680T) only adds 8 lines past the visible area
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 8, 16},  // M_PROFI
        // M_GMX: the GMX card's 640x200 extended mode (#7EFD bit 3, GMX design 2.5) on the Scorpion's 312 x 224T
        // beam. 640 px paper at 5 px/T inside the 128 T paper window, 48 px side borders at 2 px/T; the 200 lines
        // 4 above the standard 192-line window (ScreenGmx, gmxgeometry.h)
        {736, 288, 640, 200, 48, 44, 448, 64, 32, 8, 16},  // M_GMX
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 16, 16},  // M_BRD
        // M_SCORPION: 312 lines x 224T = 69888T frame - same 312-line geometry as
        // M_ZX48 (Pentagon's row differs only in vSyncLines 16 vs 8)
        {352, 288, 256, 192, 48, 48, 448, 64, 32, 8, 16},  // M_SCORPION
        // M_PROFIHR: the same 64 us (224 base T) line as M_PROFI; the frame length and INT come from the sync PROM's
        // upper half and the CPU runs its hi-res clock (PortDecoder_Profi::SyncFrame, design-hires.md).
        // 512x240 paper drawn at 4 px/T inside the 128 T paper window; the paper starts 24 lines
        // above the standard one (240 lines centred on the 192-line window). Storage is wider than
        // the beam: 48 px side borders at 2 px/T.
        {608, 288, 512, 240, 48, 24, 448, 64, 32, 8, 16},  // M_PROFIHR
        {720, 288, 720, 288, 0, 0, 448, 64, 24, 16, 16},   // M_TSZX (see M_TS16)
        // M_SPRINTER (ScreenSprinter; Sprinter tdd-video §2): 736x288 visible pixels at 14 MHz
        // (4 per T) of the 896-pixel x 320 / 312-line raster, the 640x256 picture at (48, 16).
        // Unlike the ZX rasters, line 0 / T 0 is the first VISIBLE pixel (MAME's frame origin,
        // where the mode table's INT positions are measured); lines 288..319 are blanking.
        // vSync + vBlank only make maxFrameTiming 320 x 224; ScreenSprinter sets the zones
        // and the 312-line frame itself
        {736, 288, 640, 256, 48, 16, 448, 64, 16, 16, 16},  // M_SPRINTER
        // M_NEXT (ScreenNext): the 360x288 HDMI picture (zxula_timing.vhd) of the 7 MHz pixel clock at two sub-pixels each
        // (the 512-pixel Timex hi-res and Layer 2's 640x256 get one each) with every line twice: the 320x256 grid at
        // (32, 32) in the 48K / 128K families (NextPictureWindow::Origin), the 512x384 paper at (96, 96). The beam timing
        // is the ZX family's (GetTimingDescriptor); the fields after the sizes are not used for the drawing
        {720, 576, 512, 384, 96, 96, 448, 64, 32, 8, 16},  // M_NEXT
    };

    /// The rows of the model's modes: the generic rows, except for the models with a raster of their own, which
    /// ApplyModelGeometry writes over them (Pentagon 2.666 LE: the board's visible window)
    RasterDescriptor rasterDescriptors[M_MAX];

    // Default color table: 0RRrrrGG gggBBbbb
    uint16_t spec_colors[16] = {0x0000, 0x0010, 0x4000, 0x4010, 0x0200, 0x0210, 0x4200, 0x4210,
                                0x0000, 0x0018, 0x6000, 0x6018, 0x0300, 0x0318, 0x6300, 0x6318};

    const uint32_t cr[8] = {col_r(0), col_r(1), col_r(2), col_r(3), col_r(4), col_r(5), col_r(6), col_r(7)};

    const uint32_t cg[8] = {col_g(0), col_g(1), col_g(2), col_g(3), col_g(4), col_g(5), col_g(6), col_g(7)};

    const uint32_t cb[2][4] = {{col_b(0), col_b(3), col_b(5), col_b(7)}, {col_b(0), col_b(3), col_b(4), col_b(7)}};

protected:
    EmulatorContext* _context = nullptr;
    EmulatorState* _state = nullptr;
    Core* _system = nullptr;
    Z80* _cpu = nullptr;
    Memory* _memory = nullptr;
    ModuleLogger* _logger;

    uint8_t _activeScreen;

    /// Latches after every video port write of the current and previous frame (cold: port handlers only)
    videomap::VideoWriteLog _videoWriteLog;
    uint8_t* _activeScreenMemoryOffset;
    uint8_t _borderColor;
    /// Bits of the border colour the machine keeps: 3 (8 colours), 4 on machines whose border goes through a 16-entry
    /// palette with a bright bit (Pentagon 2.666 LE: FE colour + NOT A3, hardware-reference.md §6.3)
    uint8_t _borderMask = 0x07;
    /// The paper is not drawn: the border colour over the whole frame (Pentagon 2.666 LE undefined video modes, D-8)
    bool _paperHidden = false;
    /// The model whose geometry rasterDescriptors holds (ApplyModelGeometry)
    MEM_MODEL _geometryModel = MM_SPECTRUM48;
    bool _geometryApplied = false;

    // Frame-level screen switch tracking (zero overhead when HUD disabled)
    bool _feature_hud_enabled = false;
    uint8_t _screenSwitchCount = 0;

    VideoModeEnum _mode = M_NUL;
    /// The machine's own mode code of a model whose VideoModeEnum never changes (NoteMachineModeCode); known only while the
    /// machine's events are watched
    uint8_t _machineModeCode = 0;
    bool _machineModeKnown = false;
    RasterState _rasterState;
    FramebufferDescriptor _framebuffer;
    DisplayViewport _displayViewport;  // Current viewport for display cropping

    uint32_t _prevTstate = 0;  // Previous Draw call t-state value (since emulation is not concurrent as in hardware -
                               // we need to know what time period to replay)

    // A screen that catches up on its own events (CatchesUpOnEvents): the CPU clock at the end of the last step
    // (NoteStepEnd), where the per-step draw would stand; a step to be drawn at its end all the same
    uint32_t _stepEndCpuT = 0;
    bool _drawAtStepEnd = false;

bool _turboRenderSkip = false;  // Turbo render decimation: set only for the CPU cycle of a skipped turbo frame

    /// region <Obsolete>
    // NOTE (2026-09-08 audit, Scorpion task): this table is positionally under-filled -
    // 17 initializers for M_MAX slots - so M_GMX, M_BRD and the appended M_SCORPION slot
    // stay null. Intentionally left as-is: the table belongs to the obsolete draw path.
    DrawCallback _currentDrawCallback;
    DrawCallback _nullCallback;
    DrawCallback _drawCallback;
    DrawCallback _borderCallback;

    DrawCallback _drawCallbacks[M_MAX] = {
        &Screen::DrawNull,      // M_NUL
        &Screen::DrawNull,      // M_ZX48 - drawn by ScreenZX
        &Screen::DrawNull,      // M_ZX128
        &Screen::DrawNull,      // M_PENTAGON128K
        &Screen::DrawPMC,       // M_PMC
        &Screen::DrawP16,       // M_P16
        &Screen::DrawP384,      // M_P384
        &Screen::DrawPHR,       // M_PHR
        &Screen::DrawTimex,     // M_TIMEX
        &Screen::DrawNull,      // M_TS16 - TSConf modes are ScreenTSConf's (PLAN #41 phase 3)
        &Screen::DrawNull,      // M_TS256
        &Screen::DrawNull,      // M_TSTX
        &Screen::DrawATM16,     // M_ATM16
        &Screen::DrawATMHiRes,  // M_ATMHR
        &Screen::DrawATM2Text,  // M_ATMTX
        &Screen::DrawATM3Text,  // M_ATMTL
        &Screen::DrawNull,      // M_PROFI - own renderer is ScreenZX (M_PROFI) / ScreenProfi (M_PROFIHR), never this obsolete table
        &Screen::DrawGMX,       // M_GMX
        &Screen::DrawNull       // M_BRD
    };

public:
    VideoControl _vid;

    /// endregion </Obsolete>

    /// region <Static methods>
    static std::string GetColorName(uint8_t color);
    /// endregion </Static methods>

    /// region <Constructors / Destructors>
public:
    Screen() = delete;  // Disable default constructor; C++ 11 feature
    Screen(EmulatorContext* context);
    virtual ~Screen();
    /// endregion </Constructors / Destructors>

    /// region <Initialization>
public:
    virtual void CreateTables() = 0;

    virtual void Reset();

    virtual void InitFrame();
    /// Re-detects the video mode from the ports and config and applies it when it changed (DetectRaster); with a
    /// RasterDeferral open only noted, and done once when the last one closes
    void InitRaster();
    /// Holds InitRaster off while it lives (scopes nest): the mode the ports select at its end is applied once, the
    /// modes they pass through meanwhile are never set up. A snapshot load from its reset to its paging: the reset's
    /// transient mode (the ATM's EGA) and its framebuffer are not built just to be replaced. Nothing may draw or
    /// paint while one is open (the CPU held, closed before the loader paints the picture)
    class RasterDeferral
    {
    public:
        explicit RasterDeferral(Screen* screen);
        ~RasterDeferral();
        RasterDeferral(const RasterDeferral&) = delete;
        RasterDeferral& operator=(const RasterDeferral&) = delete;

    private:
        Screen* _screen;
    };
    virtual void InitMemoryCounters();
    /// endregion </Initialization>

protected:
    /// The model's mode detection behind InitRaster
    virtual void DetectRaster();
    /// After a detection switched the mode from `from`: video_mode for whoever watches the machine's events
    /// (gsdebughooks.h). One load and test when nobody does
    void NoteVideoModeChange(VideoModeEnum from);
    /// A model with one VideoModeEnum and modes of its own (the Next's layer setup, the Sprinter's picture) tells
    /// video_mode by its own code: `code` is the code now, compared with the one of the last detection (the frame start),
    /// told when it differs (value the new code, detail the old one). Call it only while the machine's events are watched,
    /// and ForgetMachineModeCode otherwise: a change made while nobody watched is never told late
    void NoteMachineModeCode(uint8_t code);
    void ForgetMachineModeCode() { _machineModeKnown = false; }

public:

    /// region <Video mode detection>
protected:
    /// Result of the per-model video mode detection: port/config state -> (mode, raster)
    struct ModeSelection
    {
        VideoModeEnum mode;
        RasterModeEnum raster;
        bool paperHidden = false;  ///< the border colour over the whole frame (undefined modes of some machines)
    };

    /// Writes the model's own raster rows over the generic ones (once per model; Pentagon 2.666 LE)
    void ApplyModelGeometry(MEM_MODEL model);

    /// Single routing point: maps the machine model to its per-family
    /// detector. InitRaster calls only this; adding a model family means
    /// one case here plus one DetectMode* implementation.
    ModeSelection DetectVideoMode(MEM_MODEL model) const;

    /// Per-model-family detection - each method fully owns its family's
    /// mode + raster decision based on the current emulator port state
    ModeSelection DetectModeZX48(const EmulatorState& state) const;
    ModeSelection DetectModeZX128(const EmulatorState& state) const;
    ModeSelection DetectModePentagon(const EmulatorState& state) const;
    ModeSelection DetectModeATM1(const EmulatorState& state) const;
    ModeSelection DetectModeATM2(const EmulatorState& state) const;
    ModeSelection DetectModeATM3(const EmulatorState& state) const;
    ModeSelection DetectModeProfi(const EmulatorState& state) const;
    ModeSelection DetectModeScorpion(const EmulatorState& state) const;
    ModeSelection DetectModeGMX(const EmulatorState& state) const;
    ModeSelection DetectModeP2666(const EmulatorState& state) const;
    ModeSelection DetectModeLegacy(const EmulatorState& state) const;
    /// endregion </Video mode detection>

    /// region <Frame lifecycle>
public:
    void handleFrameStart();
    void handleFrameEnd();
    /// endregion </Frame lifecycle>

public:
    virtual void SetVideoMode(VideoModeEnum mode);
    virtual void SetActiveScreen(SpectrumScreenEnum screen);
    virtual void SetBorderColor(uint8_t color);
    /// The border color at a reset: taken over without drawing anything (no beam position to flush to)
    void ResetBorderColor(uint8_t color) { _borderColor = color & _borderMask; }
    /// The machine's programmable palette (EmulatorState::atm.palette) changed: renderers that keep colour tables
    /// built from it rebuild them. The caller flushes the picture up to the write first (UpdateScreen)
    virtual void RefreshProgrammablePalette() {}

    virtual VideoModeEnum GetVideoMode();
    virtual uint8_t GetActiveScreen();
    virtual uint8_t GetBorderColor();
    virtual uint32_t GetCurrentTstate();

    /// Video debug translation (PLAN #42 phase 3): the latches the picture's
    /// geometry and memory depend on now, and their history over the current
    /// and the previous frame (videowritelog.h)
    videomap::VideoLatches CaptureVideoLatches() const;
    const videomap::VideoWriteLog& GetVideoWriteLog() const { return _videoWriteLog; }
    /// After a port handler changed video state: log the latches with the frame T and the I/O's PC
    /// (only when they differ from the last entry; cold - port handlers only)
    void NoteVideoWrite();
    /// A write into a video table (a palette entry, the Sprinter's mode table) at the current T;
    /// `address` = the table address (palette cell, video RAM address). Cold: called by the device
    /// only when a table byte changed
    void NoteVideoTableWrite(videomap::VideoTable table, uint32_t address);
    /// A picture the machine keeps outside the RAM pages, for the screen digest (screendigest.h):
    /// false = none (the digest hashes RAM pages); the Sprinter hashes its video RAM
    virtual bool DigestSurface(ScreenDigestSurface& out) const { (void)out; return false; }
    /// The picture as pen / palette indices (framebufferexport.h, format=index): false = none on this
    /// machine; the Sprinter answers its 2 048 pens for the 736 x 288 window, from the state now
    virtual bool IndexedFrame(std::vector<uint16_t>& pens, uint16_t& width, uint16_t& height, std::string& encoding) const
    {
        (void)pens; (void)width; (void)height; (void)encoding;
        return false;
    }
    /// A machine family's own latches (VideoLatches::rgMod ...): the Sprinter overrides it
    virtual void CaptureFamilyLatches(videomap::VideoLatches& latches) const { (void)latches; }

    /// @brief Read-only access to the calculated raster zone boundaries
    /// (t-state ranges for blank/border/screen areas, vertical and horizontal)
    const RasterState& GetRasterState() const { return _rasterState; }

    /// Test observability: raster timing of the active mode. _rasterState is
    /// refreshed by SetVideoMode, i.e. after InitRaster applied a mode change.
    uint32_t GetMaxFrameTiming() const { return _rasterState.maxFrameTiming; }
    uint32_t GetTstatesPerLine() const { return _rasterState.tstatesPerLine; }

    virtual void UpdateScreen() = 0;
    /// Every change of what the picture shows calls this screen's own catch-up before it lands (video RAM, palette,
    /// border, mode registers): the per-step UpdateScreen is then needed only on the frame's last step (it draws
    /// the tail) and where something looks mid-frame (the end of a direct run, a pause). MainLoop reads it at the
    /// frame start. Default false: the classic screens draw from the per-step call
    virtual bool CatchesUpOnEvents() const { return false; }
    /// MainLoop, after every step but the frame's last on a screen that catches up on its events: the CPU clock the
    /// step ended at, which a catch-up before a change in the next step draws to (CatchUpToStepStart). A step
    /// marked for it (_drawAtStepEnd) is drawn here as the per-step call would have drawn it
    void NoteStepEnd(uint32_t cpuT)
    {
        _stepEndCpuT = cpuT;
        if (_drawAtStepEnd) [[unlikely]]
            UpdateScreen();
    }
    /// Before a change of what the picture shows lands in the middle of a step (a write to video RAM, a port write):
    /// draw up to where the step began, as the per-step draw had. No-op on the screens without the event rule
    virtual void CatchUpToStepStart() {}
    virtual void DrawPeriod(uint32_t fromTstate, uint32_t toTstate);
    virtual void Draw(uint32_t tstate);

    /// Render the inclusive frame T-state range [from, to]. DrawPeriod calls it
    /// once per catch-up; renderers override it to loop without per-T dispatch.
    /// The contract: nothing the picture is drawn from changes inside one call (video RAM, border, palette, mode).
    /// The call runs on the emulation thread with the CPU stopped, and every change catches the beam up before it
    /// lands (CatchUpToStepStart), so a change always falls between two calls. The time resolution of the picture
    /// is set by where the callers cut the frame, never by the renderer: a renderer may draw any part of its range
    /// in any order or in blocks, as long as each pixel shows what it would show drawn T by T
    /// (docs/emulator/design/video/screen-rendering-pipeline.md, "The event rule and the DrawRange contract")
    virtual void DrawRange(uint32_t fromTstate, uint32_t toTstate);

    /// @brief Reset the previous t-state tracker used by DrawPeriod
    /// Must be called after AdjustFrameCounters() wraps z80.t to prevent
    /// DrawPeriod from seeing fromTstate > toTstate across the frame boundary
    void ResetPrevTstate() { _prevTstate = 0; }
    /// Draw cursor save/restore for TTD live-state snapshots taken mid-frame. Restored after the CPU: a snapshot
    /// is taken between steps, so the CPU clock is also the step end of the event rule
    uint32_t GetPrevTstate() const { return _prevTstate; }
    void SetPrevTstate(uint32_t tstate);

    /// @brief Suspend contingent per-t-state rendering for the current CPU
    /// frame cycle (turbo render decimation - see MainLoop::RunFrame).
    /// While set, DrawPeriod returns immediately; _prevTstate tracking in
    /// UpdateScreen callers still advances, so the beam position stays fresh.
    /// Must only be set for the duration of a skipped turbo frame's CPU cycle
    /// - never across frame boundaries, so manual debug stepping and the
    /// frame-end batch/latch paths are never affected.
    void SetTurboRenderSkip(bool skip) { _turboRenderSkip = skip; }
    /// The machine frame being run will not be shown (turbo decimation): a
    /// device drawing its own picture may skip drawing too
    bool IsTurboRenderSkip() const { return _turboRenderSkip; }

    /// @brief Frame T-state of the first pixel of the active mode's display window
    uint32_t GetPaperStartTstate() const
    {
        return _rasterState.screenAreaStart + _rasterState.screenLineAreaStart;
    }

    virtual void RenderOnlyMainScreen();

    /// Where the temporal effect's ZX frame sits in this machine's framebuffer: ZX frame
    /// pixel (x, y) is framebuffer pixels x0 + x * scaleX .. + scaleX - 1 on line y0 + y.
    /// A ZX raster: the whole framebuffer, scale 1. The Sprinter's Spectrum mode: the
    /// 352 x 288 ZX frame at (16, 0) of its 736 x 288 one, every ZX pixel two 14 MHz pixels
    struct TemporalWindow
    {
        int x0 = 0;
        int y0 = 0;
        int scaleX = 1;
        int width = 0;   ///< ZX frame size (0: no window)
        int height = 0;
    };
    /// What the temporal effect gets from one latched frame (TemporalInput)
    struct TemporalFrame
    {
        const uint16_t* planeB = nullptr;  ///< ZX plane B, width x height (nullptr: none this frame)
        int width = 0;
        int height = 0;
        uint32_t palette[16] = {};         ///< the 16 ZX colors the frame is drawn in (GetRGBAPalette16)
        TemporalWindow window;
        std::string notApplicable;         ///< no ZX screen on this machine now, and why ("" = n/a)
    };

    /// region <ZX DLSS plane B>
    /// Per-pixel meaning of the rendered frame (feature zxdlss), written by the
    /// renderer in the same pass as the RGBA pixel, same size and layout as the
    /// framebuffer. One uint16 per pixel:
    ///   bits 0-7   attribute byte the beam used for this pixel (0 on the border)
    ///   bits 8-11  color index 0..15 (bright * 8 + color)
    ///   bit  12    ink (1) / paper (0)
    ///   bits 13-14 role: 0 not drawn, 1 screen, 2 border
    /// Only the per-T ZX renderer (ScreenHQ) writes it; other modes leave 0.
    static constexpr uint16_t kPlaneBInk = 1u << 12;
    static constexpr uint16_t kPlaneBRoleScreen = 1u << 13;
    static constexpr uint16_t kPlaneBRoleBorder = 2u << 13;
    static constexpr uint16_t kPlaneBRoleMask = 3u << 13;

    /// Threading: the live buffer belongs to the thread that renders (the
    /// emulation thread, or a TTD replay while the emulation thread is paused).
    /// The zxdlss feature can change on any thread, so UpdateFeatureCache only
    /// records the wanted state; InitFrame applies it at the next frame start
    /// on the rendering thread. Other threads read plane B through
    /// CopyPresentedPlaneB, latched with the framebuffer under _presentMutex.
    bool IsPlaneBEnabled() const { return _planeBEnabled; }
    /// Allocates (enabled) or frees (disabled) the buffer; renderers pick their
    /// plane-B variant here, so the disabled path runs exactly the old code.
    /// Rendering thread only (or with the emulation thread paused).
    virtual void SetPlaneBEnabled(bool enabled);
    /// @return the live plane B (nullptr when disabled); count = pixels.
    /// Rendering thread only (or with the emulation thread paused).
    uint16_t* GetPlaneB(size_t* count);
    /// Any thread: plane B of the frame CopyPresentedFramebuffer serves.
    /// @return false when plane B is off or nothing is latched yet
    bool CopyPresentedPlaneB(std::vector<uint16_t>& dst);
    /// endregion </ZX DLSS plane B>

    /// @brief Render entire screen at frame end when ScreenHQ=OFF (batch rendering mode)
    /// Called by MainLoop::OnFrameEnd() instead of per-t-state Draw() calls.
    /// Override in ScreenZX to use RenderScreen_Batch8 for 25x faster rendering.
    virtual void RenderFrameBatch();

    /// region <Feature cache - ScreenHQ>
    /// @brief Update cached feature flag state (called by FeatureManager::onFeatureChanged)
    /// Components cache their feature flags for performance to avoid map lookups in hot paths.
    void UpdateFeatureCache();

    /// @brief Refresh cached memory pointers after memory migration
    /// Called by Memory when transitioning between heap and shared memory.
    /// This ensures _activeScreenMemoryOffset points to current memory.
    void RefreshMemoryPointers();

    /// @brief Check if ScreenHQ mode is enabled (per-t-state rendering for demo compatibility)
    /// When false, batch 8-pixel rendering is used for performance
    bool IsScreenHQEnabled() const
    {
        return _feature_screenhq_enabled;
    }

protected:
    // Cached feature flag (updated by UpdateFeatureCache)
    bool _feature_screenhq_enabled = true;  // Default ON for demo compatibility

    // ZX DLSS plane B (see SetPlaneBEnabled); sized with the framebuffer
    bool _planeBEnabled = false;
    std::atomic<bool> _planeBWanted{false};     // set by UpdateFeatureCache on any thread
    std::vector<uint16_t> _planeB;
    void ResizePlaneB();
    void ApplyPlaneBRequest();                  // InitFrame: wanted -> enabled, rendering thread
    /// endregion </Feature cache>

    virtual void SaveScreen();
    virtual void SaveZXSpectrumNativeScreen();

    /// region <Framebuffer related>
protected:
    void AllocateFramebuffer(VideoModeEnum mode);
    void DeallocateFramebuffer();

    // Presentation (latched) framebuffer QUEUE: complete-frame snapshots
    // taken at frame end on the emulation thread. GUI consumers read these
    // copies instead of the live _framebuffer, which the emulator overwrites
    // concurrently (the source of mid-frame tearing).
    //
    // A/V sync (frame presenter design, section 3): every slot gets the time its sound is heard
    // (StampPresentTiming), and readers are served the frame due at their time (CopyFrameAt). The audio path's ring
    // and device buffer (~52 ms) are the video's delay; nothing is configured.
    //
    // Temporal effects (ZX DLSS) delay the video further: the algorithm's
    // look-ahead + 1 frame for its worker (TemporalEffects::VideoDelayFrames,
    // 7 for mod-tpgwafsd). The queue holds that many frames plus the write slot.
    static constexpr size_t PRESENT_SLOTS = 12;  // > max delay (11) + write slot
    /// The longest video delay the slots hold, after the frame's end: the frame and the one after it are still held
    /// when the later one is due (the latch is up to a period before the frame's end, the next latch overwrites the
    /// oldest slot), with a period to spare for the clock's jitter. A temporal effect's look-ahead (at most 11) is
    /// part of the delay, not added to it
    static constexpr size_t kMaxVideoDelayFrames = PRESENT_SLOTS - 3;
    uint8_t* _presentSlots[PRESENT_SLOTS] = {};
    /// SetPresentRing: read when the slots are sized (at the framebuffer's allocation); a screen keeps what it had
    static inline std::atomic<bool> s_presentRing{true};
    /// The slots were sized with the ring off: the presented-frame readers serve the frame as drawn
    bool _presentRingOff = false;
    // Serial of the frame each slot holds (never reset, unlike the latch counter):
    // temporal effects write their output back into the slot of its frame
    uint64_t _presentSlotSerial[PRESENT_SLOTS] = {};
    // Per slot: the temporal effect's output is in it / a reader was served it
    // (under _presentMutex; "shown" is set by the const reader path)
    bool _presentSlotProcessed[PRESENT_SLOTS] = {};
    // Per slot: the temporal effect's generation its frame was queued in (0: not queued, the output never comes):
    // while that generation lasts, the output is still to come (SlotAwaitsOutputLocked)
    uint64_t _presentSlotQueuedIn[PRESENT_SLOTS] = {};
    // Per slot: the version of its pixels (PresentFrameInfo::content), new with every write into it
    uint64_t _presentSlotContent[PRESENT_SLOTS] = {};
    void NewSlotContentLocked(size_t index);
    /// A latch's pixels into slot `index`, compared on the way with the slot latched before: true when they are the
    /// same bytes (a static picture). Their version then stays (LatchedContentLocked), so readers holding it neither
    /// copy nor draw the frame again
    bool LatchPixelsLocked(size_t index, const uint8_t* pixels);
    void LatchedContentLocked(size_t index, bool repeated);
    mutable bool _presentSlotShown[PRESENT_SLOTS] = {};
    mutable std::atomic<bool> _showingProcessed{false};  // the slot readers get now holds processed output
    zxdlss::FrameReport _presentSlotReport[PRESENT_SLOTS];   // what the effect did to each slot's frame
    mutable zxdlss::FrameReport _shownReport;               // ... to the one served last (under _presentMutex)
    uint64_t _presentSerial = 0;
    uint64_t _presentLatchCounter = 0;  // Total frames latched (next write index)
    size_t _presentBufferSize = 0;  // Authoritative size for readers; set under _presentMutex
    std::mutex _presentMutex;
    // Plane B latched with each present slot (under _presentMutex); empty while
    // plane B is off, so the feature-off latch copies nothing
    std::vector<uint16_t> _presentPlaneB[PRESENT_SLOTS];
    const uint8_t* PresentedSlotLocked(size_t* index) const;  // the slot CopyPresentedFramebuffer serves: due now

    // Tests: called on the temporal worker before each output is written back (declared before _temporal: the worker
    // is joined first)
    std::function<void(uint64_t serial)> _temporalWriteGate;
    // Temporal effects (created on first use: no worker thread otherwise)
    std::unique_ptr<TemporalEffects> _temporal;
    // The effect the latch queued frames to (under _presentMutex): the readers ask it whether a slot's output is to
    // come
    TemporalEffects* _temporalQueued = nullptr;
    /// The slot's frame went to the temporal effect and its output has not come yet, but will (its generation lasts)
    bool SlotAwaitsOutputLocked(size_t index) const;
    std::mutex _temporalCreateMutex;
    std::atomic<uint8_t> _temporalDelayFrames{0};  // video delay the effect needs, + 1 for smooth motion's read ahead (0 = off)
    int _audioExtraDelayFrames = 0;                // emulation thread: what SoundManager was told
    bool _temporalRestoreScreenHQ = false;         // switched on for the effect: off again with it
    bool _temporalRestoreZXDLSS = false;
    TemporalEffects::WriteResult WriteTemporalOutput(uint64_t serial, const uint8_t* rgb, int width, int height,
                                                     const zxdlss::FrameReport& report);  // worker thread
    TemporalWindow _presentSlotWindow[PRESENT_SLOTS];  // where each slot's ZX frame is (under _presentMutex)

    // Frame times (frame presenter design, section 3), under _presentMutex
    struct PresentSlotTiming
    {
        int64_t latchNs = 0;
        int64_t targetNs = 0;
        float fraction = 1.0f;  // where in the machine frame it was latched (an external picture: mid-frame)
        bool timed = false;
        FrameClockSource source = FrameClockSource::None;
        int64_t periodNs = 0;   // the machine frame's nominal period it was timed with
    };
    PresentSlotTiming _presentSlotTiming[PRESENT_SLOTS];
    FrameClock _frameClock;                    // emulation thread, under _presentMutex for the stats readers
    bool _stampingActive = false;              // a frame clock runs: untimed slots are pending, not unclocked
    uint64_t _lastStampedSerial = 0;
    bool _haveLastStamp = false;
    uint64_t _lastStampAudioEnd = 0;
    bool _lastStampHadAudio = false;
    int64_t _lastStampEmulatedEnd = 0;
    bool _lastStampHadEmulated = false;
    int64_t _lastStampTemporal = 0;  // the temporal effect's delay at the last stamp: a change cuts the frame clock
    std::atomic<bool> _frameClockResetPending{false};
    // Feature `lowlatency`: frames are due at their latch, not when their sound is heard (any thread writes, the
    // emulation thread and the readers read)
    std::atomic<bool> _lowLatency{false};
    void ResetSlotTimingLocked(size_t index);
    /// The slots readers may be served by time, oldest first (caller holds _presentMutex)
    size_t EligibleSlotsLocked(size_t* indices) const;
    int64_t SlotTargetLocked(size_t index) const;
    /// A reader got the slot: the temporal effect's marks (raw or processed on screen); any reader
    void MarkServedLocked(size_t index) const;
    /// ... and it is what a window shows: the shown frame's delay readout (GetPresentDelayUs, GetShownDelayFrames).
    /// Not for a screenshot or a capture (CopyPresentedFramebuffer)
    void MarkShownLocked(size_t index) const;
    // Readers copy a slot outside _presentMutex, the slot pinned: the emulation thread's latch and stamp never wait
    // for a copy of another slot. A writer of a pinned slot (the latch, the temporal worker, a resize) waits for it
    uint32_t _presentSlotPins[PRESENT_SLOTS] = {};
    uint32_t _presentPinWaiters = 0;
    std::condition_variable _presentSlotUnpinned;
    /// Wait until slot `index` (PRESENT_SLOTS: every slot) is not pinned; the caller holds `lock` on _presentMutex
    void WaitSlotUnpinnedLocked(std::unique_lock<std::mutex>& lock, size_t index);
    /// Release the pins a reader took (PRESENT_SLOTS: none)
    void UnpinSlots(size_t first, size_t second);
    uint64_t _earlyServed = 0;  // CopyFrameAt calls with nothing due yet (under _presentMutex)
    /// The slot a refresh reaching the screen at hostNs shows, and the one after it (PRESENT_SLOTS: none). A temporal
    /// effect's frames are served only once its look-ahead has passed them, as when the delay was counted in frames.
    /// @return false when nothing is latched
    bool ChooseSlotLocked(int64_t hostNs, size_t* chosen, size_t* next, bool* early) const;
    mutable uint64_t _shownSerial = 0;     // the frame served last (under _presentMutex)
    mutable int64_t _shownDelayNs = 0;     // its target minus its latch
    TemporalFrame _temporalFrame;                      // emulation thread: reused every latch

    /// Emulation thread, at the latch, while an algorithm is selected: the frame's ZX
    /// plane B, palette and window. Default: the live plane B as the framebuffer
    /// (a ZX raster). A machine whose picture is not a ZX raster (the Sprinter) gives
    /// its ZX screen in ZX geometry, or none with the reason (notApplicable)
    virtual void TemporalInput(TemporalFrame& frame);
    void UpdateAudioDelay();                                                              // emulation thread

    // User-forced Pentagon overscan (see SetOverscanForced)
    bool _overscanForced = false;

    // RasterDeferral: the scopes open, and an InitRaster held off by them
    uint32_t _rasterDeferrals = 0;
    bool _rasterDeferred = false;

    // External picture source (SetExternalPicture): its descriptor, and the
    // present delay in its frames (converted from the native delay)
    std::atomic<bool> _externalActive{false};  // read by GUI threads (descriptor, present delay)
    FramebufferDescriptor _external;
    uint32_t _externalFramePeriodUs = 0;
    void (*_externalSettle)(void* owner) = nullptr;  // SetExternalSettle (emulation thread)
    void* _externalSettleOwner = nullptr;
    void (*_externalCatchUp)(void* owner) = nullptr;  // SetExternalCatchUp (emulation thread)
    void* _externalCatchUpOwner = nullptr;
    /// The monitor's current picture and its geometry (the external picture while one is active); emulation
    /// thread, or a thread that knows it is parked
    bool CaptureCurrentFrame(FrameSnapshot& out) const;
    // SnapshotLive: one request at a time, served by the emulation thread
    std::mutex _liveRequestMutex;
    std::mutex _liveMutex;
    std::condition_variable _liveCv;
    std::atomic<bool> _livePending{false};
    bool _liveDone = false;
    bool _liveOk = false;
    FrameSnapshot _liveResult;

    /// Geometry of the frame in each present slot (under _presentMutex)
    PictureGeometry _presentSlotGeometry[PRESENT_SLOTS];
    /// The geometry of the machine's own frame as it is now / of the external picture (emulation thread)
    PictureGeometry DescribeNativeFrame() const;
    PictureGeometry DescribeExternalFrame() const;
    PictureGeometry DescribeExternalFrame(uint64_t frameNumber) const;
    /// The present queue's slots for frames of `size` bytes (caller holds _presentMutex)
    void ResizePresentSlotsLocked(std::unique_lock<std::mutex>& lock, size_t size);
    /// Copy one frame into the next present slot (caller holds _presentMutex)
    void LatchIntoSlotLocked(const uint8_t* frame);
    void PostVideoModeChanged();

    // Wall-clock (steady) timestamp of the last LatchFramebuffer, in us.
    // GUI consumers compute video presentation latency = paint time - this.
    std::atomic<uint64_t> _lastLatchTimestampUs{0};

public:
    /// @brief Latch the completed frame into the presentation buffer.
    /// Call on the emulation thread at frame end, after rendering is finished.
    /// Holds _presentMutex only for one SIMD frame copy (~40us for 352x288).
    void LatchFramebuffer();

    /// @brief Flush the present queue and publish the current framebuffer.
    ///
    /// The present queue exists for A/V sync: CopyPresentedFramebuffer() serves
    /// the frame whose sound is heard now, so video trails the latch by the
    /// audio path's latency. That is right while frames keep arriving and wrong
    /// after a seek, where the machine repaints once and stops — a plain latch
    /// would leave the UI showing a queued older frame with nothing coming to
    /// push it through.
    ///
    /// Discarding the queue rather than back-filling it is what matches the
    /// hardware analogy: the delay line is emptied, the new frame becomes the
    /// only content, and normal playback repopulates it on resume.
    void FlushAndPresentFramebuffer();

    /// Steady-clock timestamp (us) of the last completed latch (0 = never)
    uint64_t GetLastLatchTimestampUs() const { return _lastLatchTimestampUs.load(std::memory_order_acquire); }

    /// The audio path's own delay in machine frames (the DRC ring target 40 ms + the device buffer ~12 ms, 2.6 frames
    /// at 50 Hz, rounded down): the look-ahead a temporal effect gets without delaying the sound further
    static constexpr uint8_t kAudioPathDelayFrames = 2;
    static_assert(kAudioPathDelayFrames < kMaxVideoDelayFrames);

    /// Tests: `gate` runs on the temporal worker before each output is written back (it may block, holding the
    /// output back). Set before the first SetTemporalAlgorithm; released before the screen goes
    void SetTemporalWriteGateForTest(std::function<void(uint64_t serial)> gate) { _temporalWriteGate = std::move(gate); }

    /// The video's delay behind the latch in frames: the audio path's, or more while a temporal effect needs its
    /// look-ahead (the audio is delayed by the difference). Feature `lowlatency`: the look-ahead only (0 without one)
    uint8_t GetEffectivePresentDelayFrames() const
    {
        const uint8_t temporal = _temporalDelayFrames.load(std::memory_order_acquire);
        const uint8_t floor = _lowLatency.load(std::memory_order_acquire) ? 0 : kAudioPathDelayFrames;
        const uint8_t native = temporal > floor ? temporal : floor;
        return IsExternalPictureActive() ? ExternalDelayFrames(native) : native;
    }
    /// The native delay (machine frames) as external frames of the same
    /// duration, rounded to the nearest frame
    uint8_t ExternalDelayFrames(uint8_t nativeFrames) const;

    /// @brief Temporal effect run on every frame before presentation (ZX DLSS
    /// de-flicker, core/src/emulator/video/zxdlss): the registry name of the
    /// algorithm, "" = off. Any thread. The algorithm needs plane B: switching it
    /// on switches the features zxdlss + screenhq on, switching it off restores
    /// them. On a mode without a ZX raster the effect stays inactive (see stats).
    /// @return false for an unknown algorithm name
    bool SetTemporalAlgorithm(const std::string& name);
    std::string GetTemporalAlgorithm();
    TemporalEffects::Stats GetTemporalStats();


    /// The frame served last: its target minus its latch, in microseconds (the video's delay as measured; before
    /// any frame was served: GetEffectivePresentDelayFrames periods)
    uint32_t GetPresentDelayUs();
    /// The frame served last: how many frames were latched after it (0 = the newest)
    uint32_t GetShownDelayFrames();
    /// One machine frame in microseconds (the native present delay's unit)
    uint32_t NativeFramePeriodUs() const
    {
        const uint32_t frameTStates = (_context && _context->config.frame) ? _context->config.frame : 71680;
        return static_cast<uint32_t>(static_cast<uint64_t>(frameTStates) * 10 / 35);
    }

    /// region <Frames by time (frame presenter design, section 3)>

    /// Emulation thread, frame end, after the frame's sound was delivered: give the frames latched since the last
    /// call their target times (FrameClock: the audio clock, else the emulated clock, else the latch time)
    void StampPresentTiming(const FrameStampInput& in);

    /// Any thread: the newest frame whose target is at or before `hostNs` (steady clock, ns); the frame a refresh
    /// reaching the screen at `hostNs` shows. `nextDst` (optional, `dstSize` bytes) receives the frame after it, for
    /// blending. Frames latched but not timed yet are never served.
    /// `info->content` on the way in: the version of the pixels `dst` holds (a previous call's `info->content`); the
    /// same version is not copied again (`info->copied` false), and the slot is not pinned for it.
    /// @return false when there is no frame or `dstSize` is too small
    bool CopyFrameAt(int64_t hostNs, uint8_t* dst, size_t dstSize, PresentFrameInfo* info, uint8_t* nextDst = nullptr);

    /// Any thread: the oldest timed frame latched after `afterSerial` (0 = the oldest held), for presenting each
    /// frame once at its target. A temporal effect's frames come once it wrote them: a frame whose output is still to
    /// come (the worker behind) is waited for, never handed out raw. `markShown` false: a read ahead (smooth motion
    /// keeps the frames to come), what is on screen stays CopyFrameAt's.
    /// @return false when there is none yet
    bool CopyNextFrame(uint64_t afterSerial, uint8_t* dst, size_t dstSize, PresentFrameInfo* info,
                       bool markShown = true);

    /// Emulation side, when the machine stops (a pause, the end of a direct run): nothing plays, nothing to keep in
    /// step with. Every latched frame is due at once (a temporal effect's look-ahead still applies), so a reader
    /// after the stop gets the newest frame whatever the time, and the frame clock starts over on the next frame
    void SettlePresentTiming();

    /// Any thread: how the frames are timed (the clock, carried steps, cuts, a delay longer than the slots hold,
    /// refreshes with nothing due yet)
    PresentTimingStats GetPresentTimingStats();

    /// endregion </Frames by time>

    /// @brief Copy the latched (tear-free) frame due now (CopyFrameAt at the steady clock's now) into a
    /// caller-provided buffer. Safe to call from any thread.
    /// @param dst Destination buffer
    /// @param dstSize Destination size in bytes; must be >= framebuffer size
    /// @return true if a frame was copied
    bool CopyPresentedFramebuffer(uint8_t* dst, size_t dstSize);

    /// @brief The same, and the geometry latched with that frame (its size and the working picture's rectangle).
    /// A consumer that shows "the screen" cuts `geometry->screenWindow` out of the pixels instead of
    /// assuming where a machine puts its paper
    bool CopyPresentedFramebuffer(uint8_t* dst, size_t dstSize, PictureGeometry* geometry);

    /// @brief The presented frame and its geometry as one atomic pair (any thread).
    /// The geometry was latched with the frame, so a mode switch or a resize between the two reads
    /// cannot give a size that disagrees with the pixels
    /// @return false when there is no presented frame
    bool SnapshotPresented(FrameSnapshot& out);

    /// @brief The present ring for screens created from now on in this process (default on). A process with no
    /// presenter (unreal-runner: one machine run on its own thread, outputs written at its stops) turns it off before
    /// creating its machine: no PRESENT_SLOTS frame copies (12 x 405 KB for a 352 x 288 machine) and no copy into them
    /// at every frame end. The presented-frame readers (SnapshotPresented, CopyPresentedFramebuffer) then serve the
    /// frame as drawn, which is the finished frame at a direct run's frame-end stop. Not for a process that runs a
    /// machine on its emulation thread while others read it: the live buffer belongs to that thread
    static void SetPresentRing(bool enabled) { s_presentRing.store(enabled, std::memory_order_relaxed); }
    static bool PresentRing() { return s_presentRing.load(std::memory_order_relaxed); }

    /// @brief The frame as drawn right now: no present delay, no post-processing (ZX DLSS).
    /// The live buffer belongs to the emulation thread, so a caller's thread never reads it while that thread
    /// runs:
    ///  - `emulationParked` (stopped, or paused and confirmed parked): copied directly, with the beam position
    ///    and `partial` when the stop is inside a frame drawn per T-state;
    ///  - otherwise a one-shot request, served by the emulation thread at the end of its next rendered frame
    ///    (ServeLiveRequest), where the finished frame is copied; the caller waits up to `timeoutMs`
    /// @return false when the frame does not arrive in time (no frames: stuck emulation, no feature) or there is
    ///         no buffer
    bool SnapshotLive(FrameSnapshot& out, bool emulationParked, uint32_t timeoutMs);

    /// Emulation thread, frame end, before the frame is latched: serve a waiting SnapshotLive. One atomic read
    /// when nobody waits
    void ServeLiveRequest();

    /// Geometry of what the monitor shows now: the external picture while one is active, else the machine's own
    /// frame (size, working window, mode, source). Emulation thread, or a thread that knows it is parked: it reads
    /// renderer state. Recording and every other consumer that cuts "the screen" asks this, not the raster table
    PictureGeometry DescribeCurrentFrame() const
    {
        return IsExternalPictureActive() ? DescribeExternalFrame() : DescribeNativeFrame();
    }

    /// The working picture's rectangle in the machine's own frame, for the current video mode:
    /// the raster descriptor's screen window; modes whose window moves (TS-Conf) override this.
    /// Emulation thread (it reads renderer state)
    virtual PictureRect WorkingWindow() const;

    /// The part of the frame the enabled layers draw into, inside the frame (the ZX Next: the union of its layers'
    /// clip windows). Empty (the default) = the working window is all there is. Changes with the program's clip
    /// registers, so it is latched with each frame. Emulation thread
    virtual PictureRect ContentWindow() const { return PictureRect{}; }

    /// The picture the monitor shows: the machine's framebuffer, or the
    /// external picture while one is active (SetExternalPicture)
    FramebufferDescriptor& GetFramebufferDescriptor();
    void GetFramebufferData(uint32_t** buffer, size_t* size);

    /// region <External picture source>
    /// A video card that switches the monitor away from the machine's own
    /// raster (the TS-Conf VDAC2 card shows its FT812 picture while V_CONFIG
    /// bit 2 is set). While active:
    ///   - GetFramebufferDescriptor / GetFramebufferData describe the external
    ///     picture, so screenshots, the UI and the video wall show it;
    ///   - the machine frame end does not latch the native framebuffer
    ///     (LatchFramebuffer returns); the owner latches each of its frames
    ///     with LatchExternalFrame, at its own rate, on the emulation thread;
    ///   - the present queue is sized for the external picture, and its delay
    ///     is converted so the A/V offset stays the same at the other rate.
    /// Switching on or off, or a new size, posts NC_VIDEO_MODE_CHANGED (the
    /// consumers re-attach, as for a guest video mode switch). The owner keeps
    /// the buffer: RGBA8888 like the framebuffer, valid until it switches off
    /// or calls SetExternalPicture again. The native renderer keeps running
    /// underneath (debugger views read it through the video mappers).
    void SetExternalPicture(uint8_t* buffer, uint16_t width, uint16_t height, uint32_t framePeriodUs);
    void ClearExternalPicture();
    bool IsExternalPictureActive() const { return _externalActive.load(std::memory_order_acquire); }

    /// The emulator this screen belongs to (null for a screen made without one, as in tests)
    const EmulatorContext* GetEmulatorContext() const { return _context; }
    /// The machine's own framebuffer, whatever the monitor shows
    FramebufferDescriptor& GetNativeFramebufferDescriptor() { return _framebuffer; }
    /// Latch the external picture into the present queue (emulation thread)
    void LatchExternalFrame();
    /// The same, with the slot written by `fill` (the external picture's size) instead of copied from the external
    /// picture: an owner that makes its picture and the slot in one pass. False: nothing latched, `fill` not called
    /// `stamp`: the machine frame and the fraction of it where the owner's frame ended, for a latch off the
    /// emulation thread (it reads neither the CPU nor the frame counter); null: both as of now (emulation thread)
    struct ExternalFrameStamp
    {
        uint64_t frameNumber = 0;
        float fraction = 1.0f;
    };
    using ExternalFill = void (*)(void* context, uint8_t* slot, size_t bytes);
    bool LatchExternalFrame(ExternalFill fill, void* context, const ExternalFrameStamp* stamp = nullptr);
    /// An owner that finishes its frames on a thread of its own (the FT812 renderer) and may be a machine frame
    /// behind: `settle` returns once every frame it owes is latched. SettleExternalFrames calls it where the
    /// picture must be the machine's own (MainLoop::Park: a pause, a command, the end of run_frames). Emulation
    /// thread; a null `settle` clears it (only for the same owner)
    using ExternalSettle = void (*)(void* owner);
    void SetExternalSettle(ExternalSettle settle, void* owner);
    void SettleExternalFrames();
    /// An owner whose picture runs on a frame clock of its own (the FT812): `catchUp` makes the external picture
    /// the one of this moment, the owner's frame in flight drawn up to the CPU's position over its previous frame
    /// (display rule, docs/inprogress/2026-09-28-ttd-positioning-and-display/design.md §3). CatchUpExternalPicture
    /// calls it where the machine stops for whoever looks (a park inside a frame, a pause, the end of a direct
    /// run), next to UpdateScreen for the native picture. The present slots are not touched: as with the native
    /// picture, the monitor keeps the last finished frame. Emulation thread; a null `catchUp` clears it (only for
    /// the same owner)
    using ExternalCatchUp = void (*)(void* owner);
    void SetExternalCatchUp(ExternalCatchUp catchUp, void* owner);
    void CatchUpExternalPicture();
    /// endregion

    /// Display viewport for cropping framebuffer to display
    void SetDisplayViewport(const DisplayViewport& viewport);
    const DisplayViewport& GetDisplayViewport() const;

    /// Check if current mode is overscan (M_P384)
    bool IsOverscanMode() const { return _mode == M_P384; }

    /// User-forced Pentagon overscan (UI toggle, not guest-visible hardware).
    /// InitRaster re-detects the video mode from config/ports every frame;
    /// without this flag a manual SetVideoMode(M_P384) is reverted to the
    /// model's base mode on the next frame. Guest-programmed AlCo modes
    /// (EFF7 bits) still take priority over the override.
    void SetOverscanForced(bool forced) { _overscanForced = forced; }
    bool IsOverscanForced() const { return _overscanForced; }

    /// Get display dimensions after viewport cropping
    uint16_t GetDisplayWidth() const;
    uint16_t GetDisplayHeight() const;

    /// The picture as it looks on a screen: the viewport-cropped framebuffer in square pixels (see displaygeometry.h)
    DisplayGeometry::Size GetDisplayGeometry() const;

    /// The 16 ZX colors exactly as the renderer draws them (the first 16 entries of
    /// the live palette), in the framebuffer format RGBA8888 (LE uint32 0xAABBGGRR).
    /// The ZX-Poly composer draws with them
    /// @param colors Output array of 16 color values
    virtual void GetRGBAPalette16(uint32_t* colors);

    /// endregion </Framebuffer related>

    // Draw helpers
public:
    static std::string GetVideoModeName(VideoModeEnum mode);

    /// Physical RAM pages that make up the surface the given video mode actually
    /// displays - the source for the /state/screen/digest "mode=active" selection
    /// (P1-3). ZX-family modes keep the classic screen pages (5, plus shadow page
    /// 7 on banked models, matching the digest default). The ATM hardware modes
    /// (16c / HiRes / Text / TextLinear) interleave the 7FFD-selected video page
    /// and the page four below it - the DrawATM* bit-plane layout (atm branch):
    /// plane pairs live at {videoPage - 4, videoPage} with offsets 0x0000/0x2000.
    /// Other extended modes (Profi/GMX/TS, renderers still stubbed) fall back to
    /// the classic pages until their renderers define a surface.
    /// @param mode Current video mode (Screen::GetVideoMode())
    /// @param p7FFD Port 7FFD latch value (bit 3 selects the video page on ATM)
    /// @param bankedZX Model exposes a shadow screen (128K-class paging)
    static std::vector<uint16_t> GetActiveSurfaceRAMPages(VideoModeEnum mode, uint8_t p7FFD, bool bankedZX);

    /// Machine has a second (shadow) screen selected by 7FFD bit 3: every
    /// supported machine except the 48K
    static bool HasShadowScreen(MEM_MODEL model) { return model != MM_SPECTRUM48; }

    /// RAM page selected as the video page: 7 when 7FFD bit 3 selects the
    /// shadow screen, 5 otherwise
    static uint16_t GetVideoRAMPage(MEM_MODEL model, uint8_t p7FFD)
    {
        return (HasShadowScreen(model) && (p7FFD & 0x08)) ? 7 : 5;
    }

    /// RAM pages the current mode reads to form the picture: the video page
    /// alone for ZX-layout modes, every plane/attribute/text page otherwise
    static std::vector<uint16_t> GetDisplayedRAMPages(VideoModeEnum mode, MEM_MODEL model, uint8_t p7FFD);

    /// Picture format of a mode (colour depth, bpp, attribute cell, memory layout)
    static const VideoModeInfo& GetVideoModeInfo(VideoModeEnum mode);

    /// Current screen state - the single source for every automation module
    /// Virtual: a model family with its own renderer (TS-Conf) describes its modes
    virtual ScreenState DescribeScreenState() const;

    /// The memory the picture is read from now (`out` is replaced): a write there changes what the frame shows (the
    /// TTD timeline's `screen` tag, captured at every frame boundary of a recording, so it must stay cheap). Base: what
    /// the ZX, ATM, AlCo and Profi renderers read in the current mode, a ZX layout as the 6,912 bytes of its page
    virtual void DescribeDisplayedMemory(std::vector<ScreenMemorySpan>& out) const;

    /// The state a video family's debug mapper reads beyond the shared latches
    /// (videomap::VideoState::familyView): null for the classic families; a
    /// family with its own renderer returns a view of its state
    virtual const void* VideoFamilyView() const { return nullptr; }

    /// Horizontal beam geometry (display window, pixel clock) of a mode.
    /// timing is the descriptor the mode's timing comes from (SetVideoMode).
    static LineGeometry GetLineGeometry(VideoModeEnum mode, const RasterDescriptor& timing);

    /// Descriptor the mode's timing comes from (P384 uses Pentagon timing,
    /// ATM3 AlCo modes keep the ATM 312-line raster, ATM450 has 4 vertical-blank
    /// lines fewer - docs/inprogress/2026-10-01-atm450/frame-timing-protection.md)
    const RasterDescriptor& GetTimingDescriptor(VideoModeEnum mode) const;

    /// The raster line (0 = start of vSync) the framebuffer's first stored row is drawn from: after vSync + vBlank in
    /// every mode; the Pentagon overscan stores 16 lines more on top, so its first row is 16 lines earlier. Every
    /// beam-to-pixel mapping (the T-state LUT, TransformTstateToFramebufferCoords, the ULA beam widget) uses it
    virtual uint16_t FirstStoredRasterLine() const;

    /// Beam position, zones and the mode pixel under the beam for a frame T
    /// Virtual: a family whose raster is not blank-first (the Sprinter) describes its own zones
    virtual BeamPosition DescribeBeam(uint32_t tInFrame) const;


    void DrawNull(uint32_t n);      // Non-existing mode (skip draw)
    void DrawPMC(uint32_t n);       // Pentagon Multicolor
    void DrawP16(uint32_t n);       // Pentagon 16c
    void DrawP384(uint32_t n);      // Pentagon 384x304
    void DrawPHR(uint32_t n);       // Pentagon HiRes
    void DrawTimex(uint32_t n);     // Timex
    void DrawATM16(uint32_t n);     // ATM 16c
    void DrawATMHiRes(uint32_t n);  // ATM HiRes
    void DrawATM2Text(uint32_t n);  // ATM Text
    void DrawATM3Text(uint32_t n);  // ATM Text linear
    void DrawGMX(uint32_t n);       // GMX

    /// region <Helper methods
public:
    static std::string GetVideoVideoModeName(VideoModeEnum mode);
    static std::string GetRenderTypeName(RenderTypeEnum type);
    /// endregion </Helper methods

    /// region <Snapshot helpers>
public:
    virtual void FillBorderWithColor(uint8_t color) = 0;
    /// endregion </Snapshot helpers>

    /// region <Debug methods>
#ifdef _DEBUG
public:
    std::string DumpFramebufferInfo();
    void DumpFramebufferInfo(char* buffer, size_t len);

    std::string DumpRasterState();
    void DumpRasterState(char* buffer, size_t len);

#endif  // _DEBUG
    /// endregion </Debug methods>
};
