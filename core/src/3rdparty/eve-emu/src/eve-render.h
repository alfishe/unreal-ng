// eve-emu - the graphics engine's internals shared by eve-dl, eve-raster, eve-bitmap,
// eve-pixel and eve-output (spec §5, §6, arch §8.4).
//
// A picture is built line by line (spec §5.1): for each visible line the active display
// list runs from its start, every primitive is asked for its span on that line, and the
// span's pixels go through the per-pixel pipeline into the line buffers.
#pragma once

#include "eve-internal.h"

#include <vector>

namespace EveLib
{

// --- Display list encoding (spec §6.1) -----------------------------------------------------

enum : uint32_t
{
    kOpDisplay = 0x00,
    kOpBitmapSource = 0x01,
    kOpClearColorRgb = 0x02,
    kOpTag = 0x03,
    kOpColorRgb = 0x04,
    kOpBitmapHandle = 0x05,
    kOpCell = 0x06,
    kOpBitmapLayout = 0x07,
    kOpBitmapSize = 0x08,
    kOpAlphaFunc = 0x09,
    kOpStencilFunc = 0x0A,
    kOpBlendFunc = 0x0B,
    kOpStencilOp = 0x0C,
    kOpPointSize = 0x0D,
    kOpLineWidth = 0x0E,
    kOpClearColorA = 0x0F,
    kOpColorA = 0x10,
    kOpClearStencil = 0x11,
    kOpClearTag = 0x12,
    kOpStencilMask = 0x13,
    kOpTagMask = 0x14,
    kOpBitmapTransformA = 0x15,
    kOpBitmapTransformB = 0x16,
    kOpBitmapTransformC = 0x17,
    kOpBitmapTransformD = 0x18,
    kOpBitmapTransformE = 0x19,
    kOpBitmapTransformF = 0x1A,
    kOpScissorXy = 0x1B,
    kOpScissorSize = 0x1C,
    kOpCall = 0x1D,
    kOpJump = 0x1E,
    kOpBegin = 0x1F,
    kOpColorMask = 0x20,
    kOpEnd = 0x21,
    kOpSaveContext = 0x22,
    kOpRestoreContext = 0x23,
    kOpReturn = 0x24,
    kOpMacro = 0x25,
    kOpClear = 0x26,
    kOpVertexFormat = 0x27,
    kOpBitmapLayoutH = 0x28,
    kOpBitmapSizeH = 0x29,
    kOpPaletteSource = 0x2A,
    kOpVertexTranslateX = 0x2B,
    kOpVertexTranslateY = 0x2C,
    kOpNop = 0x2D,
};

constexpr uint32_t kOpcodeShift = 24;
constexpr uint32_t kVertexKindShift = 30;
constexpr uint32_t kVertex2f = 1;
constexpr uint32_t kVertex2ii = 2;

enum Primitive : uint8_t
{
    kPrimNone = 0,
    kPrimBitmaps = 1,
    kPrimPoints = 2,
    kPrimLines = 3,
    kPrimLineStrip = 4,
    kPrimEdgeStripR = 5,
    kPrimEdgeStripL = 6,
    kPrimEdgeStripA = 7,
    kPrimEdgeStripB = 8,
    kPrimRects = 9,
};

// Bitmap formats [PG §4.7 Table 7].
enum BitmapFormat : uint8_t
{
    kFormatArgb1555 = 0,
    kFormatL1 = 1,
    kFormatL4 = 2,
    kFormatL8 = 3,
    kFormatRgb332 = 4,
    kFormatArgb2 = 5,
    kFormatArgb4 = 6,
    kFormatRgb565 = 7,
    kFormatText8x8 = 9,
    kFormatTextVga = 10,
    kFormatBargraph = 11,
    kFormatPaletted565 = 14,
    kFormatPaletted4444 = 15,
    kFormatPaletted8 = 16,
    kFormatL2 = 17,
};

// Comparison functions [PG §4.4].
enum TestFunc : uint8_t
{
    kFuncNever = 0, kFuncLess = 1, kFuncLequal = 2, kFuncGreater = 3,
    kFuncGequal = 4, kFuncEqual = 5, kFuncNotequal = 6, kFuncAlways = 7
};

// Blend factors [PG §4.10].
enum BlendFactor : uint8_t
{
    kBlendZero = 0, kBlendOne = 1, kBlendSrcAlpha = 2, kBlendDstAlpha = 3,
    kBlendOneMinusSrcAlpha = 4, kBlendOneMinusDstAlpha = 5
};

// Stencil operations [PG §4.44]; 6 / 7 per the TS-Labs SDK names.
enum StencilOp : uint8_t
{
    kStencilZero = 0, kStencilKeep = 1, kStencilReplace = 2, kStencilIncr = 3,
    kStencilDecr = 4, kStencilInvert = 5, kStencilIncrWrap = 6, kStencilDecrWrap = 7
};

constexpr uint32_t kSubpixel = 16;          // positions are in 1/16 pixel
constexpr uint32_t kSubpixelShift = 4;
constexpr uint32_t kFixedShift = 8;         // transform coefficients: 8 fraction bits
constexpr int32_t kFixedOneTransform = 256; // 1.0 in 8.8
constexpr uint32_t kContextStackDepth = 4;  // SAVE_CONTEXT levels [PG §4.39]
constexpr uint32_t kCallStackDepth = 4;     // CALL levels [PG §4.19]
constexpr uint32_t kMacroRegisters = 2;     // REG_MACRO_0 / 1, MACRO(0 / 1)
constexpr uint32_t kMaxLineWidth = 4096;    // HSIZE is 12 bits
constexpr uint32_t kBilinearColumns = kMaxLineWidth + 2; // texel columns a BILINEAR fast span may sample
// BILINEAR scratch: two column rows, four gathered taps per pixel, the x fractions (bytes)
constexpr uint32_t kBilinearScratch = 2 * kBilinearColumns + 4 * kMaxLineWidth + kMaxLineWidth / 4;
constexpr uint32_t kMaxLines = 4096;        // VSIZE is 12 bits
static_assert(kMaxLines == kMetricsLines, "the metrics block holds one cost per line");
constexpr uint32_t kChannels = 4;           // line buffer: R, G, B, A
constexpr uint32_t kChannelMax = 255;
constexpr uint32_t kBitmapSizeBits = 9;     // BITMAP_SIZE width / height low bits
constexpr uint32_t kBitmapSizeFull = 2048;  // a width / height of 0 means 2048
constexpr uint32_t kFillCostScale = 16;     // fill cost counted in 1/16 clock

// Color mask bits of the context.
constexpr uint8_t kMaskRed = 8, kMaskGreen = 4, kMaskBlue = 2, kMaskAlpha = 1;

// The three ways a line is executed.
enum class LineMode { Draw, Probe, StateOnly };

// A vertex in 1/16 pixel, with the bitmap handle and cell it selects.
struct Vertex
{
    int32_t x, y;
    uint8_t handle, cell;
    uint32_t index;   // display list index, for probing
    uint32_t word;
};

// A palette decoded for one line (memory does not change while a line is drawn).

// The last line a drawing thread replayed from the plan whose every reaching step depends on the line only through
// a texel row (axis-aligned bitmaps) and the scissor's rows (eve-dl.cpp LineKeys): a later line with the same keys
// under the same inputs has the same pixels and cost, so they are copied instead of drawn (a magnified bitmap repeats
// each texel row over two or more screen lines)
struct LineRepeat
{
    bool valid = false;
    uint64_t record = 0, ramGWrites = 0, drawRegChanges = 0, outputVersion = 0, dlVersion = 0;
    uint32_t width = 0;
    uint64_t fillCost = 0;
    uint64_t hits = 0;          // lines copied (tests)
    std::vector<int64_t> keys;  // per reaching step: index, scissor rows hit, texel row (or 1/256 row for BILINEAR)
    std::vector<int64_t> next;  // the keys of the line being drawn
    std::unique_ptr<uint8_t[]> color{new (std::nothrow) uint8_t[kMaxLineWidth * kChannels]()};
};

// One execution of the display list for one line.
struct LineRun
{
    EveChip* chip;
    uint32_t y;            // logical line (after REG_ROTATE)
    uint32_t width;        // pixels in the line buffer
    uint8_t* color;        // kChannels bytes per pixel
    uint8_t* stencil;
    uint8_t* tag;
    uint32_t* texels;      // scratch: a span's decoded texels (kMaxLineWidth)
    uint32_t* bilinear;    // scratch of a BILINEAR span (kBilinearScratch)
    BitmapHandle* handles; // the bitmap handles the line reads and sets: the chip's, or a line worker's copy
    PaletteCache* palettes; // decoded palettes (kPaletteCacheEntries): the chip's, or a line worker's
    uint32_t* paletteNext;
    uint32_t paletteHit;   // the palette entry found last (LinePalette looks there first)
    bool fromPlan;         // drawn from the recorded walk (ExecuteLine)
    LineRepeat* repeat;    // the drawing thread's last repeatable line; null: none kept (probes)
    DecodedSpan* decodedSpans; // the magnified spans kept (kDecodedSpanSlots): the chip's, or a line worker's
    uint32_t* decodedTexels;   // their texels, kMaxLineWidth per slot
    uint32_t decodedSlot;      // the next DecodedSpan slot of the line's magnified spans
    GraphicsContext ctx;
    GraphicsContext saved[kContextStackDepth];
    uint32_t savedCount;
    uint8_t primitive;
    uint32_t vertexCount;  // since BEGIN
    Vertex previous;
    // Line cost (spec §5.2).
    uint32_t commands;
    uint64_t fillCost;     // in 1/kFillCostScale clock
    uint32_t events;       // stack misuse, unknown opcodes, cut loops
    // Probe.
    int32_t probeX;
    EvePixelSource* probe;
    uint32_t commandIndex;
    uint32_t commandWord;
    LinePlan* recording;   // set while a line's walk is recorded (ExecuteLine)
    std::atomic<uint64_t>* ramGReads; // EveSetRamGAccessTracking: the frame's read blocks (RamGAccess); null: off
    const uint32_t* macros; // kMacroRegisters words of REG_MACRO_0 / 1 given by the host (EveWalkDisplayListWords); null: the chip's
    // The tag buffer is read for this line: REG_TAG's line (REG_TAG_Y) or a probe. On
    // every other line nothing reads it and nothing in the pixel pipeline tests it, so
    // its writes are skipped (WritesTag)
    bool tagLive;
    int32_t keepLine;      // the screen line, when its pixels may be left in the frame buffer; else -1
    bool pixelsKept;       // the line's pixels were left in the frame buffer: no output
    bool remembered;       // RememberSteps wrote the line's signature
};

// Lines left in the frame buffer when unchanged (LineKept): not while RAM_G reads are tracked, every line must read
inline bool LinesKept(const EveChip& chip)
{
    return chip.lineKeepEnabled && !chip.ramGAccess;
}

// Lines drawn on the GPU (EveSetGpuDrawing); RAM_G access tracking draws on the CPU, whose spans mark the reads
inline bool GpuLines(const EveChip& chip)
{
    return chip.gpuDrawing && !chip.ramGAccess;
}

inline bool WritesTag(const LineRun& run)
{
    return run.tagLive && run.ctx.tagMask;
}

// The walk of one line, recorded for the lines after it (eve-dl.cpp, ExecuteLine).
//
// What a line's walk does to the state does not depend on the line: the words of the
// active list, REG_MACRO_0 / 1, the bitmap handles at the start of the line and the
// context (reset every line) decide it. Only the drawing depends on the line. So a walk is
// recorded once as its drawing steps - every vertex and CLEAR with the context, the handle
// and the primitive state it saw - and a later line with the same inputs replays the
// steps instead of walking the list. A bitmap step whose rows miss the line is skipped by
// the same test DrawBitmap starts with; every other step is replayed. The line's command
// count, its events and the handles it leaves behind come from the recording.
struct LinePlanStep
{
    bool clear;              // CLEAR, else a vertex
    bool rowTest;            // a bitmap vertex: skip when rely is outside [0, rowsSubpixel)
    bool extentTest;         // a point, line or rectangle: skip lines outside [yFirst, yLast]
    int64_t yFirst, yLast;   // 1/16 pixel, the line centers it can reach (a superset)
    uint8_t primitive;
    uint32_t context;        // index into LinePlan::contexts
    uint32_t vertexCount;    // since BEGIN, before this vertex
    uint32_t clearMask;
    int64_t rowsSubpixel;    // the handle's height in 1/16 pixel
    Vertex v;
    Vertex previous;
    BitmapHandle handle;     // handles[v.handle] when the vertex executed
    uint32_t commandIndex;
    uint32_t commandWord;
};

// What a drawn screen line was drawn from (eve-dl.cpp, KeepLineBySteps): the steps of the
// recorded walk that reached it, with their contexts, and the RAM_G change count then. A
// later line whose reaching steps are equal and whose RAM_G pages read by them did not
// change has the same pixels and fill cost, whatever else the display list changed.
struct LineSignature
{
    bool valid = false;
    bool readsAnyMemory = false;  // a step whose reads are not bounded (text, bargraph)
    uint64_t ramGMark = 0, drawRegChanges = 0, outputVersion = 0;
    uint64_t fillCost = 0;
    uint64_t record = 0;  // LinePlan::record and the logical line the steps were taken from
    uint32_t y = 0;
    std::vector<uint32_t> steps;  // the reaching steps: indices into recording `record` (LinePlan::history)
};

struct LinePlan
{
    bool valid = false;
    uint64_t record = 0;     // counts recordings: a kept line names the walk it replayed
    // The inputs of the recorded walk (dlVersion follows the active list's contents).
    uint64_t dlVersion = 0;
    uint32_t macro0 = 0, macro1 = 0;
    BitmapHandle startHandles[kHandleCount] = {};
    // What it did.
    BitmapHandle endHandles[kHandleCount] = {};
    uint32_t commands = 0;
    uint32_t events = 0;
    std::vector<GraphicsContext> contexts;
    std::vector<LinePlanStep> steps;
    // The steps by band of kPlanBandLines logical lines: those that may reach a line of the band, in order
    // (bandSteps[bandFirst[b] .. bandFirst[b + 1]]); a line tests these instead of every step (eve-dl.cpp IndexSteps)
    std::vector<uint32_t> bandFirst;
    std::vector<uint32_t> bandSteps;
    // The latest recordings' steps and contexts, at record % kHistory: a line's signature names its steps there, so
    // a line remembers a few indices instead of copies (a game that changes its list every frame records every frame)
    struct Recording
    {
        uint64_t record = 0;
        std::vector<GraphicsContext> contexts;
        std::vector<LinePlanStep> steps;
    };
    static constexpr uint32_t kHistory = 4;
    Recording history[kHistory];
    std::vector<LineSignature> lines;  // per screen line (kMaxLines), kept across recordings
    LineRepeat repeat;                 // the lines drawn on the chip's own thread (LineRun::repeat)
};

// --- eve-dl.cpp --------------------------------------------------------------------------------

// No RAM_G byte in [start, end) was written after the write count `mark` (EveChip::ramGWrites)
bool PagesUnchanged(const EveChip& chip, uint64_t start, uint64_t end, uint64_t mark);
void ContextDefaults(GraphicsContext& ctx);
template <LineMode Mode>
void ExecuteLine(LineRun& run);
// Bitmap size of a handle in pixels (0 means 2048). Inline: every bitmap span reads them
constexpr uint32_t kHandleHighBitsShift = kBitmapSizeBits;  // _H bits sit above the 9 low bits
constexpr uint32_t kHandleStrideLowBits = 10;
inline uint32_t HandleWidth(const BitmapHandle& h)
{
    const uint32_t width = h.widthLow | (static_cast<uint32_t>(h.widthHigh) << kHandleHighBitsShift);
    return width == 0 ? kBitmapSizeFull : width;
}
inline uint32_t HandleHeight(const BitmapHandle& h)
{
    const uint32_t height = h.heightLow | (static_cast<uint32_t>(h.heightHigh) << kHandleHighBitsShift);
    return height == 0 ? kBitmapSizeFull : height;
}
// The layout as BITMAP_LAYOUT(_H) gives it, a 0 the largest the fields hold and one more: a linestride of 0
// means 4096 bytes, a height of 0 means 2048 rows (BT8XX)
constexpr uint32_t kLayoutStrideFull = 4096, kLayoutHeightFull = 2048;
inline uint32_t HandleStride(const BitmapHandle& h)
{
    const uint32_t stride = h.strideLow | (static_cast<uint32_t>(h.strideHigh) << kHandleStrideLowBits);
    return stride == 0 ? kLayoutStrideFull : stride;
}
inline uint32_t HandleLayoutHeight(const BitmapHandle& h)
{
    const uint32_t height = h.layoutHeightLow | (static_cast<uint32_t>(h.layoutHeightHigh) << kHandleHighBitsShift);
    return height == 0 ? kLayoutHeightFull : height;
}

// --- eve-raster.cpp: points, lines, rectangles, edge strips --------------------------------------

// How far a point, line or rectangle of this radius (POINT_SIZE / LINE_WIDTH, 1/16 pixel)
// can reach beyond its vertices, 1/16 pixel, rounded up: lines farther away are not drawn
int64_t ShapeReach(uint32_t radius);
// For LINE_WIDTH `lineWidth`: the farthest distance - width of a non-zero alpha (outer) and the end - width of the full
// alpha from distance 0 (inner), INT32_MIN if none: the radii of the bands a line's row is drawn in (eve-raster.cpp
// LineRowPixels); and how far (1/16 pixel) beyond its ends a segment of extent (dx, dy) may draw, rounded up
void LineReachesOf(uint32_t lineWidth, int32_t& outer, int32_t& inner);
int64_t LineReach(uint32_t lineWidth, int64_t dx, int64_t dy);

template <LineMode Mode>
void DrawPoint(LineRun& run, const Vertex& v);
template <LineMode Mode>
void DrawLine(LineRun& run, const Vertex& a, const Vertex& b);
template <LineMode Mode>
void DrawRect(LineRun& run, const Vertex& a, const Vertex& b);
template <LineMode Mode>
void DrawEdge(LineRun& run, const Vertex& a, const Vertex& b, uint8_t primitive);

// --- eve-bitmap.cpp ------------------------------------------------------------------------------

template <LineMode Mode>
void DrawBitmap(LineRun& run, const Vertex& v);
uint32_t PixelsPerClock(uint8_t format, uint8_t filter);
void InitBitmapTables();

// --- eve-pixel.cpp: scissor, alpha, stencil, blend, mask, tag -----------------------------------

// Two 8-bit values, rounding per kMultiplyRoundDiv255. Inline: it runs per channel of every
// pixel in every translation unit that shades
constexpr uint32_t kMultiplyRoundHalf = 127; // rounding term of a division by 255
constexpr uint32_t kMultiplyShift = 8;
inline uint8_t Multiply(uint32_t a, uint32_t b)
{
    if (kMultiplyRoundDiv255)
        return static_cast<uint8_t>((a * b + kMultiplyRoundHalf) / kChannelMax);
    return static_cast<uint8_t>((a * (b + 1)) >> kMultiplyShift);
}
// Alpha 0...255 of an antialiased point / line / rectangle pixel: radius and distance to
// the shape's core in 1/16 pixel (eve-aa-table.cpp, BT8XX).
uint32_t AntialiasAlpha(uint32_t radius, uint32_t distance);
// The squared distances below which AntialiasAlpha(radius, floor(sqrt(v))) is full (255); 0
// for the thin radii, whose table is looked up.
uint64_t FullCoverageBelow(uint32_t radius);
constexpr uint32_t kAntialiasReach = 14; // the alpha is 0 beyond distance = radius + 14
template <LineMode Mode>
void Shade(LineRun& run, int32_t x, uint32_t r, uint32_t g, uint32_t b, uint32_t a);
// Shade a span of pixels [first, first + count) with packed RGBA texels (R in bits 31..24,
// A in 7..0): the same per-pixel rules as Shade<Draw>, the pipeline decided once per span
void ShadeSpan(LineRun& run, int32_t first, const uint32_t* rgba, uint32_t count);
// A span of packed texels (R in bits 31..24, A in 7..0) through the pipeline, as Shade
// does pixel by pixel: SIMD for the default blend, ShadeSpan for the rest (eve-bitmap.cpp)
void BlendSpan(LineRun& run, int32_t first, const uint32_t* texels, uint32_t count);
template <LineMode Mode>
void ClearLine(LineRun& run, uint32_t mask);
// Pixel range of the line inside the scissor rectangle and the line: [first, last).
// Clips [first, last) to the scissor and the line; false when nothing is left (inline: once per span)
inline bool ScissorSpan(const LineRun& run, int32_t& first, int32_t& last)
{
    const GraphicsContext& ctx = run.ctx;
    if (run.y < ctx.scissorY || run.y >= static_cast<uint32_t>(ctx.scissorY) + ctx.scissorHeight)
        return false;
    const int32_t left = ctx.scissorX;
    const int32_t right = ctx.scissorX + ctx.scissorWidth;
    first = first > left ? first : left;
    last = last < right ? last : right;
    if (first < 0)
        first = 0;
    if (last > static_cast<int32_t>(run.width))
        last = static_cast<int32_t>(run.width);
    return first < last;
}

// --- eve-output.cpp --------------------------------------------------------------------------------

// Screen line -> logical line under REG_ROTATE; sets whether x is mirrored.
uint32_t LogicalLine(const EveChip& chip, uint32_t screenLine, bool& mirrorX);
void OutputLine(EveChip& chip, uint32_t screenLine, const uint8_t* color, uint32_t width, bool mirrorX);
// OutputLine into `row` (`count` pixels) with the output registers given: REG_SWIZZLE and REG_CSPREAD bit 0
void OutputRow(uint32_t* row, uint32_t count, const uint8_t* color, uint32_t width, bool mirrorX, uint32_t swizzle,
               bool spread);
// Such a row is the line's pixels as ARGB8888, alpha opaque, nothing moved or swapped
bool PlainOutput(bool mirrorX, uint32_t swizzle, bool spread);
bool Portrait(const EveChip& chip);           // REG_ROTATE swaps the axes
// The touch engine (eve-touch.cpp): the touch's point as a logical line and column, when
// held; the scan's lookup of its tag.
bool TouchTagPoint(const EveChip& chip, uint32_t& line, uint32_t& column);
void TouchTagLooked(EveChip& chip, uint8_t tag);
// The lookup with the touch's point as it was when its line was drawn (REG_TOUCH_SCREEN_XY then)
void TouchTagLookedAt(EveChip& chip, uint32_t screenXy, uint8_t tag);
// A logical line of a portrait orientation into its screen column.
void OutputPortraitLine(EveChip& chip, uint32_t logicalLine, const uint8_t* color, uint32_t width);

} // namespace EveLib
