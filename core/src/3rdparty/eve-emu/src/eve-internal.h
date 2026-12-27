// eve-emu - chip context, control state and constants shared by the units.
//
// Layout (arch §8.1): the control state is trivially copyable and saved whole; the
// memory regions are captured by dirty 4 KB pages; everything else is derived and is
// rebuilt after a restore.
#pragma once

#include "eve/eve.h"
#include "eve-tunables.h"
#include "eve-inflate-timing.h"
#include "eve-jpeg-timing.h"
#include "eve-video-timing.h"
#include "eve-png-timing.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace EveLib
{

// --- Memory map (spec §1) --------------------------------------------------------------

constexpr uint32_t kAddressMask = 0x3FFFFF;  // 22-bit host address space
constexpr uint32_t kRamGBase = 0x000000;
constexpr uint32_t kRamGSize = 1024 * 1024;      // FT812; a chip uses EveChip::ramGLimit
constexpr uint32_t kChipIdAddress = 0x0C0000;
constexpr uint32_t kRomFontBase = 0x1E0000;
constexpr uint32_t kRomEnd = 0x300000;       // ROM_FONT .. ROM_FONTROOT end
constexpr uint32_t kRomFontRootAddress = 0x2FFFFC;
constexpr uint32_t kRomFontRootValue = 0x00201EE0;
constexpr uint32_t kRamDlBase = 0x300000;
constexpr uint32_t kRamDlSize = 8 * 1024;
constexpr uint32_t kDlWordBytes = 4;
constexpr uint32_t kDlWords = kRamDlSize / kDlWordBytes; // 2048 commands
constexpr uint32_t kRamRegBase = 0x302000;
constexpr uint32_t kRamRegSize = 4 * 1024;
constexpr uint32_t kRamCmdBase = 0x308000;
constexpr uint32_t kRamCmdSize = 4 * 1024;
constexpr uint32_t kRamCmdMask = kRamCmdSize - 1;
constexpr uint32_t kSpecialBase = 0x309000;
constexpr uint32_t kSpecialSize = 4 * 1024;
// The snapshot line of REG_RENDERMODE 1 (FT800's RAM_SCREENSHOT moved as the other regions;
// not in the FT81x map, observed on the reference): up to 4096 pixels of 4 bytes.
constexpr uint32_t kRamScreenshotBase = 0x3C2000;
constexpr uint32_t kRamScreenshotSize = 16 * 1024;

constexpr uint32_t kPageSize = 4096;
constexpr uint32_t kPageShift = 12;
constexpr uint32_t kChangeBlockShift = 8;  // RAM_G change tracking for kept lines
constexpr uint32_t kPagesPerWord = 64;   // dirty bits per uint64_t

// Font metric block [PG §5.5.1]: 128 width bytes, then five 32-bit words.
constexpr uint32_t kFontMetricSize = 148;
constexpr uint32_t kFontMetricFormat = 128;
constexpr uint32_t kFontMetricStride = 132;
constexpr uint32_t kFontMetricWidth = 136;
constexpr uint32_t kFontMetricHeight = 140;
constexpr uint32_t kFontMetricData = 144;
constexpr uint32_t kFirstRomFont = 16;      // ROM fonts 16...34
constexpr uint32_t kLastRomFont = 34;
constexpr uint32_t kHandleCount = 32;       // bitmap handles 0...31
constexpr uint32_t kFirstFontHandle = 16;   // handles 16...31 hold ROM fonts at reset

constexpr uint64_t kMillisecondsPerSecond = 1000;
constexpr uint32_t kPaletteEntries = 256;   // 8-bit palette indices

// Chip ID bytes at kChipIdAddress after reset (spec §1).
constexpr uint8_t kChipId[4] = {0x08, 0x12, 0x01, 0x00};

// --- VDAC4 profile (Tang Nano 20K FT812 core + BL616 coprocessor) ---------------------------
//
// RAM_G is 3 MB of SDRAM. The bus sees 2 MB (default) or all 3 MB (FT_CFG bit 0); in 2 MB mode
// 0x200000..0x2FFFFF is the ROM font image, read-only (ft_core.sv gm_ro / gm_addr).
constexpr uint32_t kVdac4RamGSize = 3 * 1024 * 1024;
constexpr uint32_t kVdac4RamG2Mb = 2 * 1024 * 1024;
constexpr uint32_t kVdac4RamG3Mb = kVdac4RamGSize;
// Clock multiplier of the power-up into ACTIVE (ft_core.sv START_ACTIVE: ext_clk = 1, mul = 8).
constexpr uint8_t kVdac4PowerUpMultiplier = 8;
// Core reset sweep: registers are rewritten one per clock for 128 clocks; meanwhile host reads
// return 0 and host write bytes are dropped (ft_core.sv clr / clearing).
constexpr uint32_t kVdac4ResetSweepClocks = 128;
// A read of REG_INT_FLAGS keeps the swap bit when a swap lands this many clocks before the
// clear or later (ft_core.sv swap_after_read = detached_swap_now || swap_recent).
constexpr uint64_t kVdac4SwapAfterReadClocks = 1;
// CMD_TEXT / CMD_NUMBER wait for usable font metrics: up to 6 s after the coprocessor reset,
// and at least 1 s after the wait began (ft_copro.h FTC_ROM_WAIT_MS, FTC_TEXT_RETRY_MS). The
// emulation polls the metrics every kVdac4TextPollMs.
constexpr uint64_t kVdac4RomWaitMs = 6000;
constexpr uint64_t kVdac4TextRetryMs = 1000;
constexpr uint64_t kVdac4TextPollMs = 1;
constexpr uint32_t kVdac4TextMax = 256;     // FTC_TEXT_MAX: characters drawn of one string

// --- Registers (spec §3) ---------------------------------------------------------------

// Logical registers. Their addresses come from the chip table (arch §12), so a unit never
// hard-codes an offset.
enum class Reg : uint8_t
{
    Id, Frames, Clock, Frequency, RenderMode, SnapY, Snapshot, SnapFormat, CpuReset,
    TapCrc, TapMask, Hcycle, Hoffset, Hsize, Hsync0, Hsync1, Vcycle, Voffset, Vsize,
    Vsync0, Vsync1, Dlswap, Rotate, Outbits, Dither, Swizzle, Cspread, PclkPol, Pclk,
    TagX, TagY, Tag, VolPb, VolSound, Sound, Play, GpioDir, Gpio, GpioxDir, Gpiox,
    IntFlags, IntEn, IntMask, PlaybackStart, PlaybackLength, PlaybackReadptr,
    PlaybackFreq, PlaybackFormat, PlaybackLoop, PlaybackPlay, PwmHz, PwmDuty, Macro0,
    Macro1, CmdRead, CmdWrite, CmdDl, TouchMode, TouchAdcMode, TouchCharge, TouchSettle,
    TouchOversample, TouchRzthresh, TouchRawXy, TouchRz, TouchScreenXy, TouchTagXy,
    TouchTag, TouchTag1Xy, TouchTag1, TouchTag2Xy, TouchTag2, TouchTag3Xy, TouchTag3,
    TouchTag4Xy, TouchTag4, TouchTransformA, TouchTransformB, TouchTransformC,
    TouchTransformD, TouchTransformE, TouchTransformF, TouchConfig, CtouchTouch4X,
    BistEn, Trim, AnaComp, SpiWidth, TouchDirectXy, TouchDirectZ1Z2, Datestamp0,
    Datestamp1, Datestamp2, Datestamp3, CmdbSpace, CmdbWrite, AdaptiveFramerate,
    Tracker, Tracker1, Tracker2, Tracker3, Tracker4, MediafifoRead, MediafifoWrite,
    Undocumented0A4, Undocumented0F0, Undocumented194, Undocumented558, Undocumented560,
    Count
};
constexpr size_t kRegCount = static_cast<size_t>(Reg::Count);

// What happens when a register is written or read.
enum class RegEffect : uint8_t
{
    None,          // stored
    Timing,        // scan timing changed
    Dlswap,        // swap request
    CpuReset,      // engine reset control
    CmdWrite,      // coprocessor kick
    CmdRead,       // coprocessor read pointer (recovery)
    CmdDl,         // display list offset set by the host
    Play,          // sound effect start
    PlaybackPlay,  // audio playback start
    MediafifoWrite, // media FIFO data arrived
    Snapshot,       // REG_RENDERMODE / REG_SNAPSHOT: a snapshot line the host asks for
    TouchMode,      // REG_TOUCH_MODE: a one-shot reading
    Pins,           // REG_GPIO(X)(_DIR): the pins (REG_GPIO and REG_GPIOX are the same pins)
    Backlight       // REG_PWM_DUTY / REG_PWM_HZ
};

enum RegFlags : uint8_t
{
    RegReadOnly = 1,      // host writes ignored
    RegDrawing = 2,       // drawing reads it: catch up the picture before a write
    RegClearOnRead = 4,   // REG_INT_FLAGS
    RegComputed = 8,      // value computed on read (REG_CLOCK, REG_CMDB_SPACE, ...)
    RegWriteOnly = 16     // reads return 0 (REG_CMDB_WRITE)
};

struct RegInfo
{
    Reg reg;
    uint32_t address;     // absolute
    uint32_t resetValue;
    uint32_t mask;        // writable / valid bits
    uint8_t flags;
    RegEffect effect;
    const char* name;
};

// --- The chip table (arch §12): one row per model -----------------------------------------

struct ChipTable
{
    EveModel model;
    const char* name;
    uint32_t ramGSize;
    uint32_t ramDlBase, ramRegBase, ramCmdBase, specialBase;
    uint8_t chipId[4];
    const RegInfo* registers; // kRegCount entries, indexed by Reg
};

const ChipTable& GetChipTable(EveModel model);

// --- Regions (arch §4.5, §8.1) ---------------------------------------------------------

enum RegionId : uint8_t
{
    RegionRamG, RegionDl0, RegionDl1, RegionReg, RegionCmd, RegionSpecial, RegionScreenshot, RegionInflight,
    RegionVdac43d,     // VDAC4 only: the 3D frame (triangles) and mesh cache (eve-vdac4-3d.cpp)
    RegionCount
};
constexpr uint32_t kFt812RegionCount = RegionVdac43d; // the FT812 regions, in this order

struct Region
{
    const char* name;
    uint8_t* base;
    uint32_t size;
    uint64_t* dirty;
    uint32_t pageCount;

    void MarkDirty(uint32_t offset) { MarkPage(offset >> kPageShift); }
    void MarkPage(uint32_t page) { dirty[page / kPagesPerWord] |= uint64_t{1} << (page % kPagesPerWord); }
    void MarkDirtyRange(uint32_t offset, uint32_t length);
};

// --- Control state (arch §8.1): trivially copyable, saved whole -------------------------------

enum class PowerMode : uint8_t { Active, Standby, Sleep, PowerDown };

enum class SpiPhase : uint8_t
{
    Idle,        // CS_N high
    Header,      // collecting the first three bytes
    ReadDummy,   // dummy byte(s) of a read
    ReadData,    // data out
    WriteData,   // data in
    HostCommand, // host command bytes
    Ignore       // undefined prefix or access refused: ignore until CS_N high
};

struct SpiState
{
    SpiPhase phase;
    uint8_t selected;
    uint8_t headerCount;
    uint8_t dummyLeft;
    uint8_t header[3];
    uint8_t writeWrapsInCmd;   // the write started inside RAM_CMD
    uint8_t reserved0[3];
    uint32_t address;          // current 22-bit address
    uint32_t bytes;            // data bytes in this transaction
};

// The single write path's pending register side effect (spec §3: it runs when the
// register's last byte is written or the transaction ends).
struct BusState
{
    uint32_t pendingRegister;  // register address + 1 whose side effect is pending, 0 = none
    uint32_t pendingOldValue;  // its value before the first byte of this write
    uint8_t cmdbFill;          // bytes collected for REG_CMDB_WRITE
    uint8_t cmdbWord[4];
    uint8_t reserved0[3];
};

struct PowerState
{
    PowerMode mode;
    uint8_t externalClock;     // CLKEXT selected
    uint8_t multiplier;        // CLKSEL [5:0], 0 = default
    uint8_t pllRange;          // CLKSEL [7:6]
    uint8_t romsPowerDown;     // PD_ROMS byte
    uint8_t reserved0[3];
    uint32_t systemClockHz;    // when active
};

struct ScanState
{
    uint64_t clocksSinceReset; // REG_CLOCK basis
    uint64_t idReadyAt;        // clocksSinceReset value at which REG_ID reads 0x7C
    uint64_t frames;           // REG_FRAMES (low 32 bits visible)
    uint64_t completedFrames;  // EveCompletedFrames
    uint32_t line;             // line in frame, 0..VCYCLE-1
    uint32_t lineClock;        // system clocks into the line
    uint8_t activeDl;          // index (0/1) of the active display list region
    uint8_t dlswapPending;     // 0, 1 (line) or 2 (frame)
    uint8_t reserved0[6];
};

// Per-handle bitmap parameters of the graphics engine (spec §6.2). Not part of the
// graphics context: they persist across lines, frames and lists. The _H commands set the
// high bits separately.
struct BitmapHandle
{
    uint32_t source;           // BITMAP_SOURCE
    uint8_t format;            // BITMAP_LAYOUT
    uint8_t filter, wrapX, wrapY; // BITMAP_SIZE
    uint16_t strideLow;        // BITMAP_LAYOUT linestride, 10 bits
    uint16_t layoutHeightLow;  // BITMAP_LAYOUT height, 9 bits
    uint16_t widthLow;         // BITMAP_SIZE width, 9 bits
    uint16_t heightLow;        // BITMAP_SIZE height, 9 bits
    uint8_t strideHigh;        // BITMAP_LAYOUT_H, 2 bits
    uint8_t layoutHeightHigh;  // BITMAP_LAYOUT_H, 2 bits
    uint8_t widthHigh;         // BITMAP_SIZE_H, 2 bits
    uint8_t heightHigh;        // BITMAP_SIZE_H, 2 bits
};

constexpr uint32_t kTransformCoefficients = 6; // BITMAP_TRANSFORM_A...F

// The graphics context (spec §6.3, [PG §4.1 Table 5]).
struct GraphicsContext
{
    uint32_t clearColorRgb;    // 0xRRGGBB
    uint32_t colorRgb;
    uint32_t paletteSource;
    int32_t transform[kTransformCoefficients]; // A, B, D, E: 8.8; C, F: 15.8
    int32_t translateX, translateY; // 1/16 pixel
    uint16_t pointSize;        // radius, 1/16 pixel
    uint16_t lineWidth;        // 1/16 pixel
    uint16_t scissorX, scissorY;
    uint16_t scissorWidth, scissorHeight;
    uint8_t clearColorA, colorA;
    uint8_t alphaFunc, alphaRef;
    uint8_t stencilFunc, stencilRef, stencilFuncMask;
    uint8_t stencilWriteMask;
    uint8_t stencilFail, stencilPass;
    uint8_t blendSrc, blendDst;
    uint8_t clearStencil, clearTag;
    uint8_t tag, tagMask;
    uint8_t colorMask;         // bit 3 R, 2 G, 1 B, 0 A
    uint8_t handle, cell;
    uint8_t vertexFormat;
    uint8_t reserved0[2];
};

struct AudioState
{
    uint64_t reserved0[4]; // version 14 and before: the timing-only engine (SoundState since 15)
};

// The sound engine (eve-audio.cpp, eve-audio-synth.cpp), one step per 48 kHz sample.
constexpr uint32_t kSynthPartials = 16;
constexpr uint32_t kSynthSineEntries = 257; // the ROM's quarter-turn sine table and its end

// The sound effect program: where it stopped at its last output sample, and its variables.
struct SynthState
{
    uint16_t amplitude[kSynthPartials]; // partial levels of the additive voice
    uint16_t increment[kSynthPartials]; // partial phase steps
    uint16_t phase[kSynthPartials];
    uint16_t levelFrom[kSynthPartials]; // envelope: the level the segment leaves ...
    uint16_t levelTo[kSynthPartials];   // ... and the one it goes to
    uint16_t out;          // the last output sample
    uint16_t counter;      // free-running sample count of the wave effects
    uint16_t wavePhase;
    uint16_t waveIncrement;
    uint16_t count;        // samples left (pips), segments left (instruments), bytes left (percussion)
    uint16_t dataAddress;  // byte address of the next envelope or percussion byte
    uint16_t time;         // sample within an envelope segment
    uint16_t ramp;         // mute ramp position
    uint16_t rampEnd;
    uint16_t value;        // the percussion sample being repeated
    uint8_t at;            // SynthAt: the effect running (or idle)
    uint8_t step;          // position inside the effect
    uint8_t kind;          // wave form of a 0x0X effect
    uint8_t go;            // pips: no new trigger came
    uint8_t repeat;        // percussion: outputs of the current sample, tone: phase step
    uint8_t trigger;       // a REG_PLAY write the program has not taken yet
    uint8_t nextClass;     // the next sound class the dispatcher tests
    uint8_t reserved0;
};

// Sample playback (REG_PLAYBACK_*).
struct PlaybackState
{
    double time;          // since the current sample, seconds (resampling)
    int32_t predictor;    // IMA ADPCM
    int32_t stepIndex;
    uint32_t readptr;
    int16_t previous;     // resampling: the samples around the output time
    int16_t current;
    uint8_t highNibble;   // ADPCM: the next sample is the byte's high nibble
    uint8_t startPending; // a REG_PLAYBACK_PLAY write the engine has not taken yet
    uint8_t reserved0[2];
};

struct SoundState
{
    SynthState synth;
    PlaybackState playback;
    uint64_t samples;       // output samples since reset
    uint64_t clockFraction; // clocks x sample rate not yet a whole sample
};

// --- Coprocessor (spec §7, arch §7) -----------------------------------------------------

constexpr uint32_t kCoproMaxParams = 16;   // fixed parameter words of the longest command
constexpr uint32_t kMatrixSize = 6;        // coefficients a..f

enum class CoproFault : uint8_t
{
    None,
    UnknownCommand,       // a code the emulator does not implement (design rule, spec §7.4)
    DisplayListOverflow,  // more than 2048 display list commands [PG §5.6], or REG_CMD_DL not word aligned
    InvalidStream,        // CMD_INFLATE data is not a valid stream
    InvalidImage,         // CMD_LOADIMAGE / video data the chip rejects
    InflightOverflow,     // the operation needs more than kInflightCapacity
    ThreeDParameters,     // VDAC4: a 3D command with invalid parameters (FTC_FAULT_3D)
    Count
};

// What the step planned by the coprocessor does when its cost has elapsed.
enum class CoproStep : uint8_t
{
    None,
    DisplayListWord,  // copy one ring word to RAM_DL
    Start,            // read a command and its fixed parameters
    Body,             // the next piece of the command in flight
    Publish,          // firmware timing: REG_CMD_READ shows the coprocessor's position
    Fault             // firmware timing: the fault the firmware reports later (CoproState::fault)
};

// The firmware's video state (CMD_PLAYVIDEO, CMD_VIDEOSTART, CMD_VIDEOFRAME): its variables
// and the chunk in progress. Kept between the commands.
struct VideoState
{
    uint32_t remaining;            // bytes of the RIFF chunk not yet read
    uint32_t frames;               // frames taken (CMD_VIDEOFRAME: not 0 once it has its frame)
    uint32_t startFrame;           // REG_FRAMES when the first frame was shown
    uint32_t rate;                 // video frames per display frame, 16.16
    uint32_t streamType;           // the last strh's fccType
    uint32_t audioBase, audioWrite; // the audio buffer in RAM_G, the write offset in it
    uint32_t chunkType, chunkSize;
    uint32_t left;                 // bytes of the chunk's body still to go through its handler
    uint32_t heldBytes;            // the bytes left of the last word read, low byte first
    uint32_t waitFrame;            // OPT_NOTEAR: REG_FRAMES when the wait began
    uint32_t options;              // the command's, as the firmware keeps them
    uint8_t held;                  // ... how many
    uint8_t audio;                 // an audio chunk came
    uint8_t audioFormat;           // VideoAudio: what is done with the audio chunks' bytes
    uint8_t looking;               // firmware timing: waiting for the display, since...
    uint64_t lookClock;            // ... this clock (the firmware's first look)
};
static_assert(sizeof(VideoState) == 64, "the state record's layout (versions 8-12)");

// Persistent coprocessor state [PG §5.7 Table 12] plus the execution state. The command
// in flight is described completely by this record and the INFLIGHT region, so a
// restore continues it exactly (arch §7).
struct CoproState
{
    // Coprocessor state of the PG (reset by CMD_COLDSTART and REG_CPURESET).
    int32_t matrix[kMatrixSize];   // a..f, 16.16
    uint32_t bgColor, fgColor, gradColor;
    uint32_t scratchHandle;
    uint32_t numberBase;
    uint32_t mediaFifoBase, mediaFifoSize;
    uint32_t fontPointers[kHandleCount]; // font metric block per handle
    uint8_t fontFirstChar[kHandleCount]; // CMD_SETFONT2 first character per handle
    uint32_t inflateEnd;           // CMD_GETPTR
    uint32_t imageAddress, imageWidth, imageHeight; // CMD_GETPROPS

    // Execution.
    EveCoproPhase phase;
    CoproFault fault;
    CoproStep step;                // planned step, applied when stall reaches 0
    uint8_t reserved0;
    uint32_t faultCommand;
    uint64_t stall;                // clocks until the planned step applies
    uint32_t stepUnits;            // size of the planned step (bytes, words)
    uint32_t ringByteOffset;       // bytes of the word at REG_CMD_READ already consumed

    // The command in flight: the in-flight record header (arch §7.4).
    uint32_t command;              // 0 = none
    uint32_t commandAddress;       // ring offset of the command word
    uint32_t params[kCoproMaxParams];
    uint32_t done;                 // progress: bytes, words or pixels done
    uint32_t total;                // size of the whole operation, when known
    uint32_t crc;                  // CMD_MEMCRC running value
    uint32_t inflightUsed;         // bytes of the INFLIGHT region the command uses
    uint32_t inputBytes;           // input recorded in INFLIGHT (fallback inflate, images)
    uint8_t decoderDone;           // the decoder reported the end of its stream
    uint8_t displayListFull;       // a state saved before 0x1FFF: REG_CMD_DL wrapped past command 2047
    uint8_t generated;             // display list words of the command are in INFLIGHT
    uint8_t stage;                 // CMD_LOADIMAGE / video: collecting, writing pixels, emitting
    uint32_t scanPos;              // image parser: offset of the next PNG chunk / JPEG marker
    uint8_t scanEntropy;           // JPEG parser: inside entropy-coded data
    uint8_t reserved2[3];
    uint32_t imageFormat;          // chosen bitmap format of the image in flight
    uint32_t flightWidth, flightHeight; // its size (GETPROPS values are set when it completes)
    uint32_t writeAddress;         // where the decoded pixels of the image in flight go
    uint32_t paletteEntries;       // PLTE entries of the indexed image in flight
    VideoState video;
};

// Line budget metrics of the last completed frame (line-budget-metrics design §3.1).
constexpr uint32_t kMetricsLines = 4096; // VSIZE is 12 bits (= kMaxLines)
struct FrameMetricsState
{
    uint64_t frame;
    uint32_t valid;
    uint32_t lines;
    uint32_t hardBudget;
    uint32_t softBudget;
    uint32_t worstLine;
    uint32_t worstClocks;
    uint64_t totalClocks;
    uint32_t linesOverSoft;
    uint32_t linesOverHard;
    uint16_t lineClocks[kMetricsLines];
};

// The control state, saved whole by EveSaveState. Coprocessor, graphics and in-flight
// parts are added by their units (see eve-copro.h).
// The animation the firmware runs while it waits (CMD_SPINNER, CMD_SCREENSAVER, CMD_SKETCH
// until CMD_STOP or CMD_COLDSTART). It and the sketch end the state record, so older
// records (version 8 without both, 9 without the sketch) load as a prefix.
enum EveAnimation : uint32_t
{
    kAnimationNone = 0,
    kAnimationSpinner = 1, // + style 0...3
    kAnimationScreensaver = 5,
    kAnimationSketch = 6,     // a dot at each new touch position (resistive touch)
    kAnimationSketchLine = 7, // dots along the way from the last position (capacitive, CMD_CSKETCH)
};

struct AnimationState
{
    uint32_t kind;     // EveAnimation
    int32_t x, y;      // spinner center, 1/16 pixel
    uint32_t scale;    // spinner lengths are shifted left by it
};

// CMD_SKETCH / CMD_CSKETCH: where they draw, and the firmware's last touch position (kept
// from one sketch to the next; all ones after reset and CMD_COLDSTART).
constexpr uint32_t kSketchNoPosition = 0xFFFFFFFF;

struct SketchState
{
    int32_t x, y;           // the bitmap's top left on the screen
    uint32_t width, height; // pixels
    uint32_t address;       // the bitmap
    uint32_t format;        // L8 (3) draws a cross of dots, anything else sets one L1 bit
    uint32_t rate;          // CMD_CSKETCH: positions per second the way is drawn with
    uint32_t lastClock;     // REG_CLOCK when the way was last drawn (or the sketch began)
    uint32_t lastPosition;  // REG_TOUCH_SCREEN_XY the last time the hook ran
};

// Firmware timing (EveSetCoprocessorTiming): the coprocessor applies a step at once, and
// the host sees REG_CMD_READ move (and INT_CMDEMPTY) when the firmware would have got there.
struct CoproTimingState
{
    uint32_t read;        // the coprocessor's own ring position while it is ahead of REG_CMD_READ
    uint8_t ahead;        // `read` is not published yet
    uint8_t woke;         // the coprocessor left its idle wait: the next step pays the wake
    uint8_t trackerReady; // CMD_TRACK has cleared the firmware's tracker table since CMD_COLDSTART
    uint8_t stall;        // 1 + the parameters read when the command waited for the rest (0: none)
    uint8_t tailIsWork;   // the clocks after the last publication are work before the idle loop
    uint64_t charged;     // firmware clocks since the last publication
    uint64_t idleSince;   // when its last step ended and it went round its idle loop
    uint64_t idleFirstHook, idleLoopHook; // the hook's clocks in the loop's first round, then
};

// CMD_INTERRUPT with a delay: the firmware arms a timer and goes on; its wait loops raise
// INT_CMDFLAG once REG_CLOCK has passed the target.
struct InterruptTimerState
{
    uint32_t target;      // REG_CLOCK value
    uint8_t armed;
    uint8_t reserved[3];
};

// Firmware timing of a command reading the media FIFO word by word (CMD_LOADIMAGE): its
// position while it is ahead of REG_MEDIAFIFO_READ; REG_CMD_READ held back (the firmware
// moves it past the command's words once, after the first FIFO word) and the clocks after
// that publication.
struct FifoTimingState
{
    uint32_t read;
    uint8_t ahead;     // `read` is not published yet
    uint8_t holdRing;  // REG_CMD_READ waits for the ring step
    uint8_t ringStep;  // that step is next
    uint8_t ringLag;   // words of the command the next publication of REG_CMD_READ leaves out
                       // (a video command's last parameter is read later)
    uint64_t ringAfter; // clocks after the ring step's publication
};

// The touch side: what the firmware's hook makes of the trackers now (its cost in the idle
// loop's rounds, kept to see how a new touch changes them).
struct TouchState
{
    uint64_t trackerHook; // the trackers' clocks in the hook's last run
    uint8_t trackFirst;   // the first CMD_TRACK has set up the table and waits for its parameters
    uint8_t engine;       // the host has touched (EveSetTouch / EveReleaseTouch): the engine runs
    uint8_t touched;      // the panel is pressed at (x, y)
    uint8_t looked;       // the scan has looked the touch's tag up this frame
    uint8_t tagChanged;   // and changed REG_TOUCH_TAG_XY / REG_TOUCH_TAG
    uint8_t sampled;      // the last reading took a touch (pressed, at or under REG_TOUCH_RZTHRESH)
    uint8_t reserved[2];
    int32_t x, y;         // the panel's reading: the pixel pressed
    uint32_t pressure;    // REG_TOUCH_RZ while pressed
    uint32_t reserved2;
};

// Firmware timing of CMD_CALIBRATE: its loops run as the firmware's would, read by read, in
// REG_CLOCK time (eve-copro-calibrate.cpp). The inputs are what the firmware saw since the
// last change of them.
struct CalibrateClockState
{
    uint64_t next;        // REG_CLOCK time of its next read
    uint64_t round;       // the start of the round it is in
    uint64_t doneAt;      // when the third tap was taken (its REG_FRAMES read)
    uint32_t raw, rz, frames, dlswap; // the inputs
    uint32_t lowest;      // the lowest REG_TOUCH_RZ of the touch
    uint32_t previous;    // the reading before (capacitive)
    uint32_t downFrames;  // REG_FRAMES when the touch came
    uint32_t divide;      // the division's clocks in this wait round
    uint8_t at;           // the read it waits for (0: not running)
    uint8_t reserved[7];
};

// The firmware's pointers a command takes when its own is negative (bit 31 set): CMD_INFLATE
// goes on at the end of the last inflate (CoproState::inflateEnd, CMD_GETPTR's), CMD_LOADIMAGE
// at the end of the last image it wrote. CMD_COLDSTART and a coprocessor reset clear both.
struct OutputPointerState
{
    uint32_t imageEnd;
    uint32_t reserved;
};

struct ControlState
{
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t model;
    uint64_t totalClocks;      // EveTotalClocks: since creation, kept across resets
    SpiState spi;
    BusState bus;
    PowerState power;
    ScanState scan;
    AudioState audio;
    CoproState copro;
    BitmapHandle handles[kHandleCount];
    GraphicsContext context;   // carried between lines unless reset per line (spec V1)
    FrameMetricsState metrics; // the last completed frame's line costs (replaced at frame end)
    AnimationState animation;  // version 9
    SketchState sketch;        // version 10
    CoproTimingState timing;   // version 11
    InterruptTimerState timer; // version 11
    FifoTimingState fifoTiming; // version 12
    TouchState touch;           // version 14
    SoundState sound;           // version 15
    CalibrateClockState calibrateClock; // version 16
    OutputPointerState pointers;        // last: version 17
};
static_assert(std::is_trivially_copyable<ControlState>::value, "ControlState must be trivially copyable");

constexpr uint32_t kStateMagic = 0x31455645; // "EVE1"
constexpr uint32_t kStateVersion = 17; // 8: FrameMetricsState, 9: AnimationState, 10: SketchState, 11: CoproTimingState, InterruptTimerState, 12: FifoTimingState, 13: VideoState's fields, 14: TouchState, 15: SoundState, 16: CalibrateClockState, 17: OutputPointerState
constexpr uint32_t kStateVersionWithoutAnimation = 8;
constexpr size_t kStateSizeWithoutAnimation = offsetof(ControlState, animation);
constexpr uint32_t kStateVersionWithoutSketch = 9;
constexpr size_t kStateSizeWithoutSketch = offsetof(ControlState, sketch);
constexpr uint32_t kStateVersionWithoutTiming = 10;
constexpr size_t kStateSizeWithoutTiming = offsetof(ControlState, timing);
constexpr uint32_t kStateVersionWithoutFifoTiming = 11;
constexpr size_t kStateSizeWithoutFifoTiming = offsetof(ControlState, fifoTiming);
constexpr uint32_t kStateVersionOldVideo = 12; // as 13, VideoState with other fields
constexpr uint32_t kStateVersionWithoutTouch = 13;
constexpr size_t kStateSizeWithoutTouch = offsetof(ControlState, touch);
constexpr uint32_t kStateVersionWithoutSound = 14;
constexpr size_t kStateSizeWithoutSound = offsetof(ControlState, sound);
constexpr uint32_t kStateVersionWithoutCalibrateClock = 15;
constexpr size_t kStateSizeWithoutCalibrateClock = offsetof(ControlState, calibrateClock);
constexpr uint32_t kStateVersionWithoutPointers = 16;
constexpr size_t kStateSizeWithoutPointers = offsetof(ControlState, pointers);

// --- VDAC4 state: saved after ControlState, only for EVE_MODEL_VDAC4 ---------------------------

constexpr uint32_t kVdac43dStack = 8;          // FTC3D_STACK
constexpr uint32_t kVdac43dMaxTris = 1280;     // FTC3D_MAX_TRIS
constexpr uint32_t kVdac43dMaxVerts = 512;     // FTC3D_MAX_VERTS
constexpr uint32_t kVdac43dMaxFaces = 1024;    // FTC3D_MAX_FACES
constexpr uint32_t kVdac43dCacheWords = 6144;  // FTC3D_CACHE_WORDS
constexpr uint32_t kVdac43dCacheItems = 16;    // FTC3D_CACHE_ITEMS
constexpr uint32_t kVdac43dDepthWords = 16384 / 2; // FTC3D_STRIP / 2: pixels of one strip

// One triangle of the 3D frame (ftc3d_tri_t without the texture attributes).
struct Vdac43dTri
{
    int32_t x[3], y[3];        // target, 1/16 pixel, clockwise (y down)
    float iz[3];               // znear / z
    uint8_t sh[3];             // light 0...255
    uint8_t textured;
    uint16_t color;            // RGB565
    int16_t y0, y1;            // target rows it touches
};
static_assert(std::is_trivially_copyable<Vdac43dTri>::value, "Vdac43dTri is copied into a region");

struct Vdac43dCached
{
    uint32_t addr, words, at;  // RAM_G words [addr, addr + 4 words) at cache word `at`
};

// The scalar 3D state (ftc3d_t); the triangles and the mesh cache are in RegionVdac43d.
struct Vdac43dState
{
    float m[12];                       // model-view, affine 3 x 4
    float stack[kVdac43dStack][12];
    uint32_t sp;
    uint32_t addr, fmt, w, h, aa;      // CMD_3D_TARGET
    float focal, znear;                // CMD_3D_PROJECT
    float lx, ly, lz;                  // CMD_3D_LIGHT, normalised
    uint32_t ambient, diffuse;
    uint32_t clear;                    // CMD_3D_CLEAR argb
    float fogNear, fogFar, colorSteps; // CMD_3D_MATERIAL
    uint32_t fogColor, material;
    uint32_t texW, texH, texFormat, texValid; // CMD_3D_TEXTURE
    uint32_t ntris, dropped;
    uint32_t lastTris, lastMs;         // CMD_3D_INFO
    uint32_t ncached, cacheUsed;
    Vdac43dCached cached[kVdac43dCacheItems];
};

struct Vdac4State
{
    uint32_t magic;            // kVdac4StateMagic
    uint32_t size;             // sizeof(Vdac4State)
    uint32_t ramGLimit;        // RAM_G the bus sees: kVdac4RamG2Mb or kVdac4RamG3Mb
    uint8_t fontsReady;        // the ESP copied the ROM font image: ROM_FONTROOT valid
    uint8_t textWaiting;       // CMD_TEXT / CMD_NUMBER wait for font metrics
    uint8_t boxScaled;         // CMD_LOADIMAGE_BOX in flight writes a downscaled image
    uint8_t reserved0;
    uint32_t resetSweepLeft;   // clocks of the core reset sweep left
    uint64_t lastSwapClock;    // totalClocks + 1 of the last display list swap, 0 = none
    uint64_t romWaitStart;     // totalClocks at the coprocessor reset (text wait)
    uint64_t textWaitStart;    // totalClocks when the text wait began
    uint32_t imageInfo[4];     // CMD_IMAGEINFO results
    uint32_t sourceWidth, sourceHeight; // the image in flight before scaling
    Vdac43dState threeD;
};
static_assert(std::is_trivially_copyable<Vdac4State>::value, "Vdac4State must be trivially copyable");
constexpr uint32_t kVdac4StateMagic = 0x34434456; // "VDC4"

// RegionVdac43d layout: the triangles, then the mesh cache words.
constexpr uint32_t kVdac43dTrisBytes = kVdac43dMaxTris * static_cast<uint32_t>(sizeof(Vdac43dTri));
constexpr uint32_t kVdac43dRegionSize = kVdac43dTrisBytes + kVdac43dCacheWords * 4;

// EveSetRamGAccessTracking: per frame, the RAM_G blocks the drawing read and the host and the coprocessor wrote.
// The reads are those of the drawing chip (the renderer's shadow with drawing on its thread), ORed by every line
// worker; the writes are the chip's own. Each set is copied at the frame's end and started again
constexpr uint32_t kRamGAccessBlockShift = 8;
constexpr uint32_t kRamGAccessBlocks = kRamGSize >> kRamGAccessBlockShift;
constexpr uint32_t kRamGAccessWords = kRamGAccessBlocks / 64;
static_assert(kRamGAccessBlocks == EVE_RAMG_BLOCKS && (1u << kRamGAccessBlockShift) == EVE_RAMG_BLOCK_BYTES,
              "the public block map");
struct RamGAccess
{
    std::atomic<uint64_t> reads[kRamGAccessWords] = {};
    uint64_t hostWrites[kRamGAccessWords] = {};
    uint64_t coproWrites[kRamGAccessWords] = {};
    // The last completed frame
    uint64_t lastReads[kRamGAccessWords] = {};
    uint64_t lastReadsFrame = 0;   // completed frames when it was folded; 0: none yet
    bool lastDrawn = false;
    uint64_t lastHostWrites[kRamGAccessWords] = {};
    uint64_t lastCoproWrites[kRamGAccessWords] = {};
    uint64_t lastWritesFrame = 0;
    uint64_t enabledAt = 0;        // completed frames when tracking was turned on: the next frame is partial
};
// Marks RAM_G [start, end) read (addresses past RAM_G are ROM: not counted)
void MarkRamGReads(std::atomic<uint64_t>* reads, uint64_t start, uint64_t end);

struct PaletteCache
{
    bool valid;
    uint8_t format;
    uint32_t source;
    uint64_t ramGWrites;  // EveChip::ramGWrites when it was decoded
    uint32_t entry[kPaletteEntries];
};

// Decoded palettes kept across lines: a frame's sprites each bring their own PALETTE_SOURCE
// and every line draws them all. An entry holds while its bytes in RAM_G were not written
// since (EveChip::ramGWrites, the page and block change counts); no write happens while a
// line is drawn (CatchUp runs first)
constexpr uint32_t kPaletteCacheEntries = 16;

// The texels of a fast NEAREST span kept for the next line: a bitmap magnified vertically (|E|
// below 1.0) samples the same texel row on neighbouring lines. Slot k holds the k-th such span
// of the last line drawn (most often the same vertex as the k-th of this one); it is reused
// while every input of its decode is equal - the row, its format, the palette, the first
// sample, the step, the count, the layout width and the wrap - and RAM_G was not written since
struct DecodedSpan
{
    bool valid;
    bool wrapX;
    uint8_t format;
    uint32_t paletteSource;
    uint32_t count;
    int32_t width;
    const uint8_t* row;
    int64_t sx;
    int64_t a;
    uint64_t ramGWrites;
};
constexpr uint32_t kDecodedSpanSlots = 16;

// A screen line kept from its last drawing (eve-dl.cpp DrawVisibleLine): the inputs it was
// drawn with. While none changed, drawing it again would give the same pixels and cost
struct LineKept
{
    bool valid;
    uint64_t ramGChanges, drawRegChanges, dlVersion, outputVersion, planRecord;
};

struct LinePlan; // eve-render.h
struct LinePlanDelete
{
    void operator()(LinePlan* plan) const;
};

struct AsyncDrawing; // eve-async.cpp
// A lookup of the touch's tag by the renderer's shadow (REG_TOUCH_TAG): the tag under the touch's point and
// REG_TOUCH_SCREEN_XY as the line was drawn; the chip takes it as it would have looked it up itself
struct TouchLook
{
    uint32_t screenXy;
    uint8_t tag;
};
struct AsyncDrawingDelete
{
    void operator()(AsyncDrawing* async) const;
};

// What drawing the lines cost the host (EveGetHostDrawStats): wall time per visible line of the frame being drawn,
// published at its end. Not chip state (never saved, compared or restored); shared by a chip and its renderer's
// shadow, so the owner reads what the renderer measured
struct HostDrawStats; // eve-dl.cpp
struct HostDrawStatsDelete
{
    void operator()(HostDrawStats* stats) const;
};

// Worker threads that draw lines of one frame side by side (EveSetDrawThreads, eve-dl.cpp DrawLinesParallel)
struct LineWorkers; // eve-dl.cpp
struct LineWorkersDelete
{
    void operator()(LineWorkers* workers) const;
};
// Fewer lines due than this: drawn on the calling thread (waking the workers costs more)
constexpr uint32_t kParallelMinLines = 8;

// Lines drawn by a GPU (EveSetGpuDrawing, eve-gpu.h)
struct GpuDrawing; // eve-gpu.cpp
struct GpuDrawingDelete
{
    void operator()(GpuDrawing* gpu) const;
};
// The device for them being made on a thread of its own (eve-gpu.cpp); deleting it waits for that thread
struct GpuOpening;
struct GpuOpeningDelete
{
    void operator()(GpuOpening* opening) const;
};

} // namespace EveLib

// --- The chip context (one allocation in EveCreate) -------------------------------------

struct EveChip
{
    const EveLib::ChipTable* table;
    EveLib::ControlState state;
    EveLib::Vdac4State vdac4State; // saved after `state` for EVE_MODEL_VDAC4 (vdac4 = true)
    bool vdac4 = false;            // EVE_MODEL_VDAC4: the profile's rules apply

    // The memory map (derived from the model and vdac4State, UpdateMemoryMap). FT812: RAM_G
    // 1 MB, the ROM from 0x1E0000.
    uint32_t ramGSize = EveLib::kRamGSize;    // RAM_G allocated
    uint32_t ramGLimit = EveLib::kRamGSize;   // RAM_G the bus sees, [0, ramGLimit)
    uint32_t romStart = EveLib::kRomFontBase; // the ROM window [romStart, kRomEnd)
    bool romBlank = false;                    // VDAC4 before the font copy: the ROM reads 0
    uint32_t regionCount = EveLib::kFt812RegionCount;

    // Configuration.
    uint32_t externalClockHz;
    const uint8_t* romImage;
    uint32_t romBase;          // first ROM address covered by romImage
    uint32_t romSize;

    // Regions (regionCount of them are in use).
    EveLib::Region regions[EveLib::RegionCount];
    std::unique_ptr<uint8_t[]> memory;     // backing store of all regions
    std::unique_ptr<uint64_t[]> dirtyBits; // backing store of all dirty bitmaps

    // Decoders (arch §6).
    const EveInflateDecoder* inflate;
    const EveImageDecoder* png;
    const EveImageDecoder* jpeg;

    // Coprocessor costs (eve-tunables.h); a test may change them.
    struct Costs
    {
        uint32_t command;
        uint32_t displayListWord;
        uint32_t memoryPerByte;
        uint32_t memcrcPerByte;
        uint32_t inflatePerOutputByte;
        uint32_t loadImagePerPixel;
    } costs;

    // The board's pins (host configuration, not saved): EveSetPinInputs, and the count of
    // changes EveGetPins reports.
    uint32_t pinInputs;
    uint64_t pinChanges;

    // The swap observer (host configuration, not saved): EveSetSwapObserver. swapSource: who wrote REG_DLSWAP for
    // the swap pending (its applied event tells it); swapToldLater: CMD_SWAP with firmware timing, whose request
    // FirmwareSwapRequested tells at its write's firmware clock.
    EveSwapCallback swapObserver;
    void* swapObserverUser;
    EveRamGWriteCallback ramGWriteObserver; // EveSetRamGWriteObserver (host configuration, not saved)
    void* ramGWriteObserverUser;
    uint8_t swapSource;
    bool swapToldLater;

    // Firmware timing (host configuration, not saved): EveSetCoprocessorTiming.
    bool firmwareTiming;
    uint64_t charge;      // firmware clocks of the step being applied
    uint64_t chargeAfter; // firmware clocks after the step's publication (its tail)
    bool unpublished;     // the step's data word is not published (it moves with a later one)
    bool stepAfterWrites; // the planned step reads the ring at its clock: after the host's writes there
    uint64_t stallClock;  // state.totalClocks when the command began to wait for its parameters
    uint64_t waitBegan;   // ... when it began to wait at all (the first of those waits)
    uint64_t wakeCredit;  // a wake early in the idle loop: clocks off the step's charge
    uint64_t waitLoopSince; // the phase of the firmware's loop in that wait: when it began
    uint64_t waitStart;     // a command waiting for its parameters: when the firmware began it
    uint64_t waitLoopAfter; // ... and from then to its wait loop (0: a wait not timed by it)
    uint32_t waitCommand;   // ... and that command
    bool waitLoopKnown;     // waitLoopSince holds that loop's beginning (else known with the cost)
    uint64_t swapWaitPublish; // CMD_DLSTART waiting for the swap: when it would have published with none
    bool ringStreamTail; // the last step before a publication was CMD_INFLATE's or CMD_LOADIMAGE's from the ring
    uint64_t swapRequestClock; // CMD_SWAP's write of REG_DLSWAP in firmware time: a frame before it does not swap
    bool waitParameter;     // a wait for a parameter or string word (not for data)
    uint64_t earlyStartClock;   // when CMD_PLAYVIDEO published its code before its options came
    bool earlyStartPublish;     // that publication is the step planned
    uint32_t storesPaid;        // firmware timing: list words whose stores the firmware made before a
                                // parameter's wait (FirmwareStoresBeforeWait), not charged again
    bool faultLate;             // firmware timing: the fault came after its command's work, not
                                // at the firmware's store of a later list word (not measured)
    bool pointerLate;           // CMD_VIDEOFRAME began without its pointer: it reads it at its end
    bool pointerWaiting;        // ... and waits for it since pointerWaitBegan
    uint64_t pointerWaitBegan;
    uint8_t lastStall;    // the wait before it, which time passed in (timing.stall's coding)
    uint8_t resumeMark;   // a command's own split of its cost at that wait: ResumeMark
    uint64_t resumeClocks;
    uint64_t sketchHookClocks; // the firmware clocks of the sketch hook's last run
    std::unique_ptr<EveLib::InflateClockModel> inflateClocks; // CMD_INFLATE's clocks
    std::unique_ptr<EveLib::PngClockModel> pngClocks;          // CMD_LOADIMAGE's of a PNG
    std::unique_ptr<EveLib::JpegClockModel> jpegClocks;        // ... of a JPEG
    std::unique_ptr<EveLib::VideoClockModel> videoClocks;      // ... of a video command
    bool videoClocksValid;     // it followed the file so far (CMD_VIDEOFRAME goes on with it)
    EveLib::ImageClockModel* imageClocks; // the one CMD_LOADIMAGE's file follows (by its first word)
    bool inflateClocksValid;   // one of them follows the command in flight (begun with firmware timing on)

    // Derived coprocessor state (never saved, rebuilt after a restore).
    bool coproBusy;                        // re-entrancy guard of the coprocessor pump
    uint64_t pumpLeft;                     // the pump's clocks not run yet: its time is REG_CLOCK - this
    std::unique_ptr<uint8_t[]> decoderState; // inflate state of a decoder that is not plain
    std::unique_ptr<uint8_t[]> workBuffer;   // decoder output before it goes to memory
    std::unique_ptr<uint8_t[]> inputBuffer;  // ring data handed to a decoder in one piece
    std::unique_ptr<uint8_t[]> imageBuffer;  // decoded image (canonical layout), CMD_LOADIMAGE
    size_t imageBufferBytes = 0;             // its size (VDAC4: grows to the largest image decoded)
    uint32_t imagePalette[EveLib::kPaletteEntries]; // its palette, for indexed PNG
    uint8_t imagePaletteBytes[2 * EveLib::kPaletteEntries]; // that palette as the firmware writes it
    bool imageDecoded;                       // imageBuffer holds the image in flight
    std::unique_ptr<uint8_t[]> vdac4Scaled;  // VDAC4 CMD_LOADIMAGE_BOX: the downscaled output (derived)
    std::unique_ptr<uint32_t[]> vdac4Depth;  // VDAC4 3D: z-buffer of one strip (derived)

    // Derived sound state. The ROM's sine table for the effect program; the host's output
    // ring (EveSetAudioOutput); the next sample at which an effect or a playback ends, found
    // by running a copy of the engine ahead, valid while its inputs (audioEventKey) stay.
    int16_t synthSine[EveLib::kSynthSineEntries];
    std::unique_ptr<int16_t[]> audioRing;
    size_t audioRingSize = 0;
    size_t audioRingStart = 0;
    size_t audioRingCount = 0;
    mutable bool audioEventValid = false;
    mutable uint64_t audioEventSample = 0;
    mutable uint64_t audioEventKey[4] = {};

    // Derived drawing state.
    std::unique_ptr<uint8_t[]> lineColor;    // line buffers (kMaxLineWidth pixels)
    std::unique_ptr<uint8_t[]> lineStencil;
    std::unique_ptr<uint8_t[]> lineTag;
    std::unique_ptr<uint32_t[]> lineTexels;  // a span's decoded texels (kMaxLineWidth)
    std::unique_ptr<uint32_t[]> lineBilinear; // a BILINEAR span's scratch (kBilinearScratch)
    // Palettes decoded for the fast path, valid while ramGWrites is unchanged: every RAM_G
    // write (BusWrite), a memory restore and a reset count
    std::unique_ptr<EveLib::PaletteCache[]> palettes; // kPaletteCacheEntries
    uint32_t paletteNext = 0;
    // The texels kept of the last line's magnified spans (DecodedSpan): kDecodedSpanSlots
    // keys and kDecodedSpanSlots x kMaxLineWidth texels
    std::unique_ptr<EveLib::DecodedSpan[]> decodedSpans;
    std::unique_ptr<uint32_t[]> decodedTexels;
    uint64_t ramGWrites = 1;
    // The walk recorded for the next lines (eve-render.h LinePlan). dlVersion counts
    // changes of the active list's contents: swaps, restores, resets
    std::unique_ptr<EveLib::LinePlan, EveLib::LinePlanDelete> linePlan;
    bool linePlanEnabled = true;  // false: every line walks the list (tests compare both)
    uint64_t dlVersion = 1;
    // Unchanged lines are not drawn again (LineKept). The inputs of a line: RAM_G
    // (ramGWrites counts changes of its contents), the registers drawing reads
    // (drawRegChanges: RegDrawing registers whose value changed), the display list
    // (dlVersion: a swap to different contents), the output (outputVersion: EveSetOutput
    // with another buffer, size or drawing switch) and the recorded walk with its handles
    std::unique_ptr<EveLib::LineKept[]> lineKept;  // kMaxLines
    // ramGWrites at the last change of each 4 KB page of RAM_G and of each 256-byte block
    // (a line's reads are checked page first, then block: palettes are 512 bytes)
    std::unique_ptr<uint64_t[]> ramGPageChanges;
    std::unique_ptr<uint64_t[]> ramGBlockChanges;
    bool lineKeepEnabled = true;           // false: every line is drawn (tests compare both)
    std::unique_ptr<EveLib::RamGAccess> ramGAccess; // EveSetRamGAccessTracking on: every line is drawn
    uint64_t drawRegChanges = 0;
    uint64_t outputVersion = 1;
    // Lines drawn by worker threads (EveSetDrawThreads): lines that replay one recorded walk whose start and end
    // handles are equal depend on nothing another of them writes. Not chip state: a host setting
    bool lineRepeatEnabled = true;  // lines with the same texel rows as the last one copied (eve-render.h LineRepeat)
    uint32_t drawThreads = 0;                       // threads drawing lines, the calling one included (0, 1: off)
    uint32_t parallelMinLines = EveLib::kParallelMinLines;
    uint64_t parallelLines = 0;                     // lines that went to a parallel batch (tests)
    std::unique_ptr<EveLib::LineWorkers, EveLib::LineWorkersDelete> lineWorkers;
    // Lines drawn by a GPU (EveSetGpuDrawing): the host's setting, the device of the thread that draws (made on a
    // thread of its own from its first lines on, the CPU drawing until it is there; a renderer's shadow has its own),
    // a device that could not be made (not tried again until the host sets it again) and why, lines of the frame in
    // flight drawn there (their costs are not measured)
    bool gpuDrawing = false;
    std::unique_ptr<EveLib::GpuDrawing, EveLib::GpuDrawingDelete> gpu;
    std::unique_ptr<EveLib::GpuOpening, EveLib::GpuOpeningDelete> gpuOpening;
    bool gpuFailed = false;
    std::string gpuFailure;
    bool gpuLinesInFrame = false;
    std::unique_ptr<uint8_t[]> probeColor;   // the same for EveProbePixel
    std::unique_ptr<uint8_t[]> probeStencil;
    std::unique_ptr<uint8_t[]> probeTag;
    std::unique_ptr<EveLineCost[]> lineCosts; // per visible line of the last frame
    uint32_t overflowLines;                  // lines over budget in the current frame
    uint32_t lineBudgetMargin;               // soft budget = hard budget minus this percent (host setting)
    uint32_t drawnLines;                     // lines of the current frame already drawn (catch-up)
    bool bitmapFastPath;                     // false: every bitmap pixel through the general path
    bool rasterSpanFill = true;              // false: rectangle, edge strip, point and line fills pixel by pixel

    // Output.
    uint32_t* framebuffer;
    uint32_t stridePixels;
    uint32_t widthCapacity;
    uint32_t heightCapacity;
    int drawing;

    // Frames left undrawn (EveSetFrameDrop): the policy, a host's pending request (EVE_DRAW_REQUESTED) and the
    // decision for the frame in flight, made at its start (a shadow takes it with the frame start)
    uint8_t frameDrop = 0;
    bool frameRequested = false;
    bool frameSkipped = false;

    // Drawing on the renderer thread (eve-async.cpp, EveSetAsyncDrawing): the chip queues what it would draw,
    // a shadow chip draws it. Declared last: the renderer stops before anything else goes
    EveConfig config;                      // as created: the shadow is made from it
    bool asyncDrawing = false;
    // REG_TAG of the last frames barrier is still the renderer's (EveFramesBarrier): stored at the first read
    bool tagPending = false;
    // Lines went to the renderer ahead since the last catch-up (CatchUpAhead)
    bool drawnAhead = false;
    // Lines with the touch's point went to the renderer: their lookups of its tag are not taken yet
    bool touchLookPending = false;
    // A shadow's: its drawing records the touch's lookups here (the chip takes them) instead of setting them
    std::vector<EveLib::TouchLook>* touchLooks = nullptr;
    std::unique_ptr<EveLib::AsyncDrawing, EveLib::AsyncDrawingDelete> async;
    std::shared_ptr<EveLib::HostDrawStats> hostStats; // EveGetHostDrawStats (EveCreate; the shadow shares it)
    // EveSetThreadStart: called on every thread the chip starts (the renderer's shadow has the owner's)
    EveThreadStartCallback threadStart = nullptr;
    void* threadStartUser = nullptr;
};

namespace EveLib
{

// --- Register access (eve-registers.cpp) ----------------------------------------------------

inline const RegInfo& RegisterInfo(const EveChip& chip, Reg reg)
{
    return chip.table->registers[static_cast<size_t>(reg)];
}
// The register at an absolute address, or nullptr for a reserved address.
const RegInfo* FindRegister(const EveChip& chip, uint32_t address);
// Stored value of a register (no read hook): inline below (the timing reads it on every event)
inline uint32_t RegGet(const EveChip& chip, Reg reg);
// Store a register value as the chip itself does (no side effect).
void RegSet(EveChip& chip, Reg reg, uint32_t value);
void ResetRegisters(EveChip& chip);
// Value a host read sees (computed registers); clear-on-read is applied by the caller.
uint32_t RegReadValue(const EveChip& chip, const RegInfo& info);
// Run the side effect of a register after a host or coprocessor write.
void CommitRegister(EveChip& chip, const RegInfo& info, uint32_t oldValue);
// Flush a pending register side effect (end of transaction or of a coprocessor chunk).
void FlushPendingRegister(EveChip& chip);

// --- Memory (eve-memory.cpp): the single write path --------------------------------------------

bool InitRegions(EveChip& chip);              // false: out of memory
void ClearRegions(EveChip& chip);
// Host or coprocessor byte write with every side effect (arch §8.2).
void BusWrite(EveChip& chip, uint32_t address, uint8_t value);
// BusWrite for a run of coprocessor stores in one step (no time passes between them): the drawing catches up once
// before the first RAM_G store and again after any other store (`caughtUp` carries it), not before every byte
void BusWriteInStep(EveChip& chip, uint32_t address, uint8_t value, bool& caughtUp);
// Host or coprocessor byte read. sideEffects = false for inspection (no clear-on-read).
uint8_t BusRead(EveChip& chip, uint32_t address);
uint8_t BusPeek(const EveChip& chip, uint32_t address);
// Pointers into the regions for internal bulk access.
uint8_t* RamG(EveChip& chip);
const uint8_t* RamG(const EveChip& chip);
uint8_t* PendingDl(EveChip& chip);
const uint8_t* ActiveDl(const EveChip& chip);
Region& PendingDlRegion(EveChip& chip);
// A RAM_G byte (address < ramGLimit) as a host write stores it, the lines due drawn before (CatchUp) by the caller
void StoreRamG(EveChip& chip, uint32_t address, uint8_t value);
// EveSetRamGAccessTracking: the frame's writes (at the frame event) and reads (when its drawing is folded) become
// the last frame's
void FoldRamGWrites(EveChip& chip);
void FoldRamGReads(EveChip& chip, bool drawn);
Region& ActiveDlRegion(EveChip& chip);
uint8_t RomByte(const EveChip& chip, uint32_t address);
uint8_t RomImageByte(const EveChip& chip, uint32_t address); // the image, even while blank
// The memory map from the model and the VDAC4 state (RAM_G limit, font copy); drawn lines and
// decoded palettes that read the old map are invalidated (catchUp: lines due so far are drawn
// with the old map first).
void UpdateMemoryMap(EveChip& chip, bool catchUp = true);

inline uint32_t LoadLe32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline void StoreLe32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

inline uint32_t RegGet(const EveChip& chip, Reg reg)
{
    // The chip works with the register's own bits; the storage may hold more.
    const RegInfo& info = RegisterInfo(chip, reg);
    const uint8_t* bytes = info.address >= kSpecialBase
                               ? chip.regions[RegionSpecial].base + (info.address - kSpecialBase)
                               : chip.regions[RegionReg].base + (info.address - kRamRegBase);
    return LoadLe32(bytes) & info.mask;
}

// --- Chip (eve-chip.cpp) -------------------------------------------------------------------

void PowerOnReset(EveChip& chip);
void InitClock(EveChip& chip);                // system clock from the power state
// Core reset (RST_PULSE, clock switch, power-down exit): keeps host command settings.
void CoreReset(EveChip& chip, bool clearRamG);
void SetLastError(const char* text);

// --- SPI (eve-spi.cpp) ---------------------------------------------------------------------

void SpiSelect(EveChip& chip, bool selected);
uint8_t SpiExchange(EveChip& chip, uint8_t mosi);
// EveWriteRamGWords (eve.h)
size_t SpiWriteRamGWords(EveChip& chip, uint32_t address, const uint8_t* words, size_t count);

// --- Timing (eve-timing.cpp) -----------------------------------------------------------------

bool ClockRunning(const EveChip& chip);
uint32_t LineClocks(const EveChip& chip);    // HCYCLE x PCLK, 0 when the scan is stopped
bool ScanRunning(const EveChip& chip);
void Advance(EveChip& chip, uint64_t clocks);
uint64_t ClocksToNextEvent(const EveChip& chip);
void RaiseInterrupt(EveChip& chip, uint32_t bits);
bool IntAsserted(const EveChip& chip);
void RequestSwap(EveChip& chip, uint32_t mode);
void ApplySwap(EveChip& chip);
// The swap observer's event (nothing without an observer): EVE_SWAP_REQUESTED or EVE_SWAP_APPLIED at `clock`
void TellSwap(EveChip& chip, uint8_t kind, uint32_t mode, bool changed, bool unscanned, uint64_t clock);
void TimingChanged(EveChip& chip);
void GetTiming(const EveChip& chip, EveTiming& out);

// --- Audio (eve-audio.cpp) -------------------------------------------------------------------

void AudioReset(EveChip& chip);
void AudioInit(EveChip& chip);          // tables from the ROM (EveCreate)
void AudioStateLoaded(EveChip& chip, bool withoutSound); // after EveLoadState (an older record: no SoundState)
void AudioStartEffect(EveChip& chip);   // REG_PLAY written with bit 0 set
void AudioPlaybackWritten(EveChip& chip, uint32_t value); // REG_PLAYBACK_PLAY written
void AudioAdvance(EveChip& chip, uint64_t clocks); // time moved: render the samples it covers
uint64_t AudioClocksToNextEvent(const EveChip& chip);
uint32_t AudioReadPointer(const EveChip& chip);

// The sound effect program (eve-audio-synth.cpp).
struct SynthTables
{
    const EveChip* chip;  // the ROM: the program's data
    const int16_t* sine;  // kSynthSineEntries
};
struct SynthIo
{
    uint16_t sound;       // REG_SOUND
    uint8_t volume;       // REG_VOL_SOUND
    bool playStored;      // the program stored REG_PLAY ...
    uint8_t play;         // ... this value
    bool effectEnded;     // an effect ended (REG_PLAY back to 0)
};
void SynthReset(const SynthTables& tables, SynthState& synth);
void SynthStep(const SynthTables& tables, SynthState& synth, SynthIo& io); // one output sample
bool SynthMayEnd(const SynthState& synth); // an effect that ends by itself is running
bool SynthIdle(const SynthState& synth);   // waiting, no trigger

// --- Coprocessor (eve-copro.cpp) ---------------------------------------------------------------

void CoproReset(EveChip& chip);               // coprocessor state to defaults
void CoproHold(EveChip& chip, bool hold);     // REG_CPURESET bit 0
void CoproKick(EveChip& chip);                // new ring data or media FIFO data
void CoproRun(EveChip& chip, uint64_t clocks); // spend clocks, apply what completes
void CoproSetFirmwareTiming(EveChip& chip, bool on); // EveSetCoprocessorTiming
void DropTimingHold(EveChip& chip);           // firmware timing: forget the unpublished step
void AnimationFrame(EveChip& chip);            // a new REG_FRAMES: the animation's REG_MACRO_0/1
void TouchFrame(EveChip& chip);                // the touch engine's reading at a frame's end
void TouchModeWritten(EveChip& chip); // REG_TOUCH_MODE written: 1 asks for one reading
void PinsWritten(EveChip& chip, Reg reg, uint32_t oldValue); // a pin register written
void BacklightWritten(EveChip& chip, uint32_t value, uint32_t oldValue);
uint32_t PinRegisterValue(const EveChip& chip, Reg reg); // REG_GPIO / REG_GPIOX as read: inputs from the board
void StartSketch(EveChip& chip);               // CMD_SKETCH / CMD_CSKETCH from the parameters
void SketchReset(EveChip& chip);               // reset and CMD_COLDSTART: no last position
void TouchChanged(EveChip& chip);              // REG_TOUCH_SCREEN_XY changed: the idle hook sees it
uint64_t CoproClocksToNextEvent(const EveChip& chip);
void CoproSwapDone(EveChip& chip);            // a pending swap completed
void CoproFrame(EveChip& chip);               // a new REG_FRAMES: a video waiting for it goes on
uint32_t CmdbSpace(const EveChip& chip);
void CmdbAppendWord(EveChip& chip, uint32_t word);
void GetCoproView(const EveChip& chip, EveCoproView& out);

// --- Drawing (eve-dl.cpp) ----------------------------------------------------------------------

void DrawingReset(EveChip& chip);             // handles and derived drawing state
uint32_t FrameLinesDue(const EveChip& chip);  // visible lines of the frame in flight passed so far
void CatchUp(EveChip& chip);                  // draw every line sampled up to now
// With the renderer on: the lines due to it ahead of the next catch-up, up to (not with) REG_TAG's line
void CatchUpAhead(EveChip& chip);
// The touch's point is on one of the screen lines [first, last) a catch-up hands the renderer now
bool TouchLineIn(const EveChip& chip, uint32_t first, uint32_t last);
// The lines of the frame in flight up to `due`: drawn (draw), or passed without drawing (CatchUp's work)
void DrawLinesTo(EveChip& chip, uint32_t due, bool draw);
void FrameStart(EveChip& chip);               // new frame: nothing drawn yet
void DisplayListSwapped(EveChip& chip, bool changed); // a new active list (changed: other words)
const uint8_t* DrawSnapshotLine(EveChip& chip, uint32_t line, uint32_t& width); // RGBA, probe buffers
uint32_t WalkDisplayList(const EveChip& chip, bool active, EveDlStepCallback onStep, void* user); // read-only
uint32_t WalkDisplayListWords(const EveChip& chip, const uint32_t* words, size_t count, uint32_t macro0,
                              uint32_t macro1, EveDlStepCallback onStep, void* user);
// REG_RENDERMODE 1 and REG_SNAPSHOT 1: line REG_SNAPY in REG_SNAPFORMAT into RAM_SCREENSHOT,
// REG_SNAPSHOT back to 0 (eve-copro-mem.cpp).
void HostSnapshot(EveChip& chip);
void DrawingInvalidate(EveChip& chip);        // derived drawing state is stale (restore)
void GetLineCost(const EveChip& chip, uint32_t line, EveLineCost& out);
void FoldFrameMetrics(EveChip& chip);          // the frame's line costs into state.metrics (frame end)
bool ProbePixel(const EveChip& chip, uint32_t x, uint32_t y, EvePixelSource& out);
void LoadRomFontHandle(EveChip& chip, uint32_t handle, uint32_t font);
void SetHandleFromMetrics(BitmapHandle& h, uint32_t format, uint32_t stride, uint32_t width, uint32_t height,
                          uint32_t source);
bool InitDrawing(EveChip& chip);               // allocate the derived drawing buffers

// --- Drawing on the renderer thread (eve-async.cpp) -------------------------------------------------

// Queued instead of drawn while chip.asyncDrawing: lines up to `due` (`ahead`: CatchUpAhead's, not a catch-up of
// the drawing on this thread), a frame start / end, a swap
void AsyncLines(EveChip& chip, uint32_t due, bool draw, bool ahead = false);
// A catch-up that found nothing new to queue after lines drawn ahead: REG_TAG of the renderer counts from here
void AsyncCatchUpPoint(EveChip& chip);
// The renderer's lookups of the touch's tag in the lines it was handed (touchLookPending): waits for it and takes
// them in order, as a catch-up drawing those lines here would have
void AsyncTakeTouchLooks(EveChip& chip);
void AsyncFrameStart(EveChip& chip);
void AsyncFrameEnd(EveChip& chip);
// The renderer still has as many drawn frames to finish as the producer may run ahead (EVE_DROP_WHEN_BEHIND)
bool AsyncRendererBehind(const EveChip& chip);
void AsyncSwapped(EveChip& chip, bool changed);
// The drawing state is stale (DrawingInvalidate): the next operation carries all of RAM_G and the list
void AsyncInvalidate(EveChip& chip);
// The chip's handles and context (and the metrics) are the truth again (reset, state load): the shadow takes them
void AsyncTakeDrawingState(EveChip& chip, bool metrics);
// Wait until the renderer drew everything queued (no-op off, or on the renderer thread)
void AsyncWait(const EveChip& chip);
// The chip whose drawing state (handles, line costs, metrics, kept lines) is current: the shadow after a wait
const EveChip& DrawingChip(const EveChip& chip);
// The renderer's lines queued for the GPU into the frame buffer (EveSetOutput with another buffer, EveSetGpuDrawing off):
// waits for the renderer (no-op off)
void AsyncFlushGpu(EveChip& chip);
// The renderer's GPU statistics added to `out` without waiting for it: its shadow's as they are when it is idle, else
// as of the last operation it finished (false: the renderer was never on)
bool AsyncAddGpuStats(const EveChip& chip, EveGpuDrawingStats& out);
// The renderer has not yet taken this thread's handles and context (metrics: its metrics block), handed on by
// AsyncTakeDrawingState with the next operation: until then this thread's copy is the drawing's state
bool AsyncDrawingStatePending(const EveChip& chip, bool metrics);
// REG_TAG as the drawing left it, into the chip's register (a host read)
void AsyncSyncTag(EveChip& chip);
// EveFramesBarrier
std::shared_ptr<HostDrawStats> MakeHostDrawStats();
void AsyncFramesBarrier(EveChip& chip);
// EveFramesBarrierTo
void AsyncFramesBarrierTo(EveChip& chip, uint64_t frameEnds);
// The REG_TAG of the last frames barrier into the chip's register, once the renderer has it: before anything reads
// the register. Logically part of that read (the barrier's store, deferred), so a const chip takes it too
void AsyncStorePendingTag(const EveChip& chip);
inline void AsyncResolveTag(const EveChip& chip)
{
    if (chip.tagPending) // rare: only after a frames barrier
        AsyncStorePendingTag(chip);
}
// The registers are the truth again (reset, state load, memory restored): a pending REG_TAG is dropped
void AsyncDropPendingTag(EveChip& chip);

// --- VDAC4 3D (eve-vdac4-3d.cpp) ---------------------------------------------------------------

void Vdac43dReset(EveChip& chip);              // ftc3d_reset
bool Vdac43dExecute(EveChip& chip);            // a 3D command; false: FTC_FAULT_3D

// --- State (eve-state.cpp) ---------------------------------------------------------------------

void StateLoaded(EveChip& chip);              // after EveLoadState
void MemoryRestored(EveChip& chip);           // after the host wrote the regions back
void CoproStateLoaded(EveChip& chip);         // restart an operation in flight

// --- Decoders (eve-decoders.cpp) -------------------------------------------------------------

// Select the decoder of each kind (arch §6.2); false + EveLastError when one is missing.
bool ResolveDecoders(EveChip& chip, const EveDecoders* decoders);

} // namespace EveLib
