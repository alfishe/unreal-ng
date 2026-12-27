// eve-emu - firmware timing of the coprocessor (verification plan step 5).
//
// Every number here is a count of firmware instructions between two moves of REG_CMD_READ,
// measured on the firmware reference (tools/firmware: the FT81x coprocessor firmware run by
// a J1 interpreter) and taken as system clocks (V6: one instruction per clock, TO VERIFY on a
// card). tools/verify/timing.py measures them; tools/verify/fuzz.py --timing checks them.
#include "eve-copro.h"
#include "eve-render.h"

#include <algorithm>
#include <bitset>
#include <cstdlib>

namespace EveLib
{

namespace
{

constexpr uint64_t kUnmeasured = 0; // commands not measured yet: no clocks
constexpr uint32_t kCommandCodes = 0x100;
constexpr uint32_t kWordAlignMask = kRingWordBytes - 1;

constexpr uint32_t CeilDiv(uint32_t a, uint32_t b)
{
    return (a + b - 1) / b;
}

// Commands whose clocks do not depend on their parameters.
struct StartTable
{
    uint64_t clocks[kCommandCodes];
};

constexpr StartTable BuildStartTable()
{
    StartTable t{};
    for (uint64_t& c : t.clocks)
        c = kUnmeasured;
    auto set = [&t](uint32_t code, uint64_t clocks) { t.clocks[code & (kCommandCodes - 1)] = clocks; };
    set(kCmdSwap, 55);
    set(kCmdBgcolor, 80);
    set(kCmdFgcolor, 80);
    set(kCmdGradcolor, 80);
    set(kCmdSetbase, 80);
    set(kCmdSetscratch, 80);
    set(kCmdColdstart, 608);
    set(kCmdGetprops, 170);
    set(kCmdRegread, 114);
    set(kCmdGetptr, 90);
    set(kCmdLoadidentity, 94);
    set(kCmdTranslate, 133);
    set(kCmdSetmatrix, 281);
    set(kCmdGetmatrix, 309);
    set(kCmdSetfont, 119);
    set(kCmdSetfont2, 435);
    set(kCmdRomfont, 403);
    set(kCmdMediafifo, 124);
    set(kCmdStop, 57);
    return t;
}

constexpr StartTable kStart = BuildStartTable();

// The firmware's poll of its hooks (in the wait loops, and once in CMD_DLSTART): more when
// the tracker table is set up, when the interrupt timer is armed, more again when it is due.
constexpr uint64_t kDlstart = 87;
constexpr uint64_t kDlstartTimerArmed = 14;
constexpr uint64_t kDlstartTimerDue = 13;
constexpr uint64_t kDlstartReadsClock = 61; // CMD_DLSTART's poll reads REG_CLOCK this far into it

// CMD_INTERRUPT: 0 raises the flag at once; a delay arms the timer at REG_CLOCK +
// muldiv(delay, REG_FREQUENCY, 1000).
constexpr uint64_t kInterruptNow = 95;
constexpr uint64_t kInterruptArm = 109; // + the muldiv

// CMD_TRACK: the first one after reset or CMD_COLDSTART clears the tracker table.
constexpr uint64_t kTrack = 166;
constexpr uint64_t kTrackFirst = 896;
constexpr uint32_t kTrackParameters = 3;
constexpr uint64_t kTrackResumeLeft[kTrackParameters] = {143, 117, 90}; // it reads its parameters at the end

// CMD_SCALE: the firmware keeps the inverse (screen -> bitmap) matrix and takes 1/sx and
// 1/sy with its muldiv(0x10000, 0x10000, s).
constexpr uint64_t kScale = 233;
constexpr int32_t kFixedOneValue = 0x10000;

// CMD_ROTATE: sine and cosine from a quarter-wave table of 256 entries; a lookup costs more
// when it mirrors the index and when it negates the value.
constexpr uint64_t kRotate = 426;
constexpr uint64_t kSineFold = 3;
constexpr int32_t kSineQuarter = 0x100;          // table steps per quarter turn
constexpr uint32_t kSineHalfMask = 0x1FF;
constexpr uint32_t kSineNegative = 0x200;
constexpr uint32_t kAngleToSine = 6;             // 65536 per turn -> 1024 per turn

} // namespace

uint64_t SineLookupClocks(int32_t x)
{
    const uint32_t bits = static_cast<uint32_t>(x);
    return ((bits & kSineHalfMask) > static_cast<uint32_t>(kSineQuarter) - 1 ? kSineFold : 0) +
           ((bits & kSineNegative) ? kSineFold : 0);
}

namespace
{

uint64_t RotateClocks(uint32_t angle)
{
    const int32_t cosine = kSineQuarter - (static_cast<int32_t>(angle) >> kAngleToSine);
    return kRotate + SineLookupClocks(cosine) + SineLookupClocks(cosine - kSineQuarter);
}

// CMD_SETROTATE: the firmware turns the touch transform from the old orientation
// (REG_ROTATE) to the new one; [old][new].
constexpr uint32_t kRotations = 8, kPortraitBit = 2;
constexpr uint64_t kSetrotateUndone = 33, kSetrotatePortraitUndone = 56;
constexpr uint16_t kSetrotateClocks[kRotations][kRotations] = {
    {123, 301, 268, 268, 212, 212, 179, 357}, {301, 123, 268, 268, 212, 212, 357, 179},
    {268, 268, 235, 413, 357, 179, 324, 324}, {268, 268, 413, 235, 179, 357, 324, 324},
    {212, 212, 357, 179, 123, 301, 268, 268}, {212, 212, 179, 357, 301, 123, 268, 268},
    {179, 357, 324, 324, 268, 268, 235, 413}, {357, 179, 324, 324, 268, 268, 413, 235},
};

// CMD_SETBITMAP: the line stride of the formats with less than a byte per pixel and of the
// text formats takes a few more instructions.
uint64_t SetbitmapClocks(uint32_t format)
{
    switch (format)
    {
    case kFormatL1:
    case kFormatText8x8:
    case kFormatL2:
        return 416;
    case kFormatL4:
        return 415;
    case kFormatTextVga:
        return 417;
    default:
        return 412;
    }
}

// CMD_MEMSET / CMD_MEMZERO: bytes up to a word boundary and after the last whole word one by
// one, whole words through an unrolled loop of kFillBlockWords.
constexpr uint64_t kMemsetBase = 205;
constexpr uint64_t kMemzeroBase = 180;
constexpr uint64_t kFillByte = 8;
constexpr uint64_t kFillWord = 1;
constexpr uint64_t kFillBlock = 32;
constexpr uint32_t kFillBlockWords = 128;

uint64_t FillClocks(uint64_t base, uint32_t address, uint32_t count)
{
    const uint32_t toBoundary = (kRingWordBytes - (address & kWordAlignMask)) & kWordAlignMask;
    const uint32_t lead = count < toBoundary ? count : toBoundary;
    const uint32_t words = (count - lead) / kRingWordBytes;
    const uint32_t tail = (count - lead) & kWordAlignMask;
    uint64_t clocks = base + kFillByte * (lead + tail);
    if (words != 0)
        clocks += kFillWord * words + kFillBlock * CeilDiv(words, kFillBlockWords);
    return clocks;
}

// CMD_MEMCPY / CMD_APPEND: words when both addresses and the size are word aligned (an
// unrolled loop of kCopyBlockWords), otherwise byte by byte.
constexpr uint64_t kMemcpyBase = 151;
constexpr uint64_t kAppendBase = 145;
constexpr uint64_t kCopyBytesExtra = 1;
constexpr uint64_t kCopyByte = 10;
constexpr uint64_t kCopyWord = 5;
constexpr uint64_t kCopyBlock = 32;
constexpr uint32_t kCopyBlockWords = 60;

// `modeCount`: the size that picks words or bytes (the whole command's); `count`: the bytes counted
uint64_t CopyClocksAs(uint64_t base, uint32_t destination, uint32_t source, uint64_t modeCount, uint64_t count)
{
    if ((destination | source | modeCount) & kWordAlignMask)
        return base + kCopyBytesExtra + kCopyByte * count;
    const uint64_t words = count / kRingWordBytes;
    return words == 0 ? base : base + kCopyWord * words + kCopyBlock * ((words + kCopyBlockWords - 1) / kCopyBlockWords);
}

uint64_t CopyClocks(uint64_t base, uint32_t destination, uint32_t source, uint32_t count)
{
    return CopyClocksAs(base, destination, source, count, count);
}

// CMD_SNAPSHOT / SNAPSHOT2: a fixed part, then per line a fixed part and the copy loop of
// CMD_MEMCPY from the line buffer (word aligned) without its base.
constexpr uint64_t kSnapshot = 106, kSnapshot2 = 232, kSnapshotLine = 73;
// CMD_SNAPSHOT2 with the scan running (REG_PCLK not 0): it waits for the scan's flag (two
// looks while set, one while clear), slows the scan, and puts REG_PCLK and REG_VCYCLE back
// at the end.
constexpr uint64_t kSnapshot2ScanWait = 46, kSnapshot2ScanRestore = 10;
constexpr uint64_t kNoBase = 0;

// CMD_MEMCRC: whole words through the CRC unit (blocks of kCrcBlockWords after the first
// word), bytes before and after them bit by bit.
constexpr uint64_t kMemcrcBase = 210;
constexpr uint64_t kCrcFirstWord = 14;
constexpr uint64_t kCrcWord = 1;
constexpr uint64_t kCrcBlock = 23;
constexpr uint32_t kCrcBlockWords = 256;
constexpr uint64_t kCrcBytesSetup = 1039;
constexpr uint64_t kCrcByte = 220;

uint64_t CrcClocks(uint32_t address, uint32_t count)
{
    const uint32_t toBoundary = (kRingWordBytes - (address & kWordAlignMask)) & kWordAlignMask;
    const uint32_t lead = count < toBoundary ? count : toBoundary;
    const uint32_t words = (count - lead) / kRingWordBytes;
    const uint32_t tail = (count - lead) & kWordAlignMask;
    auto bytes = [](uint32_t n) { return n == 0 ? 0 : kCrcBytesSetup + kCrcByte * n; };
    uint64_t clocks = kMemcrcBase + bytes(lead) + bytes(tail);
    if (words != 0)
        clocks += kCrcFirstWord + kCrcWord * (words - 1) + kCrcBlock * CeilDiv(words - 1, kCrcBlockWords);
    return clocks;
}

// CMD_MEMWRITE: REG_CMD_READ moves as each data word is fetched. Word mode when the address
// and the size are word aligned; else the bytes are stored one by one after each fetch.
constexpr uint64_t kMemwriteEmpty = 121;     // + 1 in byte mode
constexpr uint64_t kMemwriteFirst = 144;   // the command and its first data word
constexpr uint64_t kMemwriteWord = 42;
constexpr uint64_t kMemwriteWordTail = 19;
// A data word that is not there: the firmware waits for it in a loop like the idle one,
// which begins this long before the word's usual publication
constexpr uint64_t kMemwriteLookToPublish = 28;
constexpr uint64_t kMemwriteByteWord = 87;
constexpr uint64_t kMemwriteByteTail = 45;
constexpr uint64_t kMemwriteTailByte = 5;

bool MemwriteByteMode(const CoproState& c)
{
    return ((c.params[0] | c.params[1]) & kWordAlignMask) != 0;
}

// The clocks of a data word: the first with the command's own work
uint64_t MemwriteWordClocks(const CoproState& c, bool first)
{
    return first ? kMemwriteFirst : MemwriteByteMode(c) ? kMemwriteByteWord : kMemwriteWord;
}

// From the wait's beginning (the last word's publication) to its loop's beginning
int64_t MemwriteWaitLoop(uint64_t wordClocks)
{
    return static_cast<int64_t>(wordClocks) - static_cast<int64_t>(kMemwriteLookToPublish);
}

} // namespace

uint64_t FirmwareCopyClocks(uint64_t base, uint32_t destination, uint32_t source, uint32_t count)
{
    return CopyClocks(base, destination, source, count);
}

// The firmware's muldiv (a x b / c, rounded towards zero): the absolute values multiplied to
// 64 bits, divided in 32 shift-and-subtract steps, the sign put back. A step costs one more
// clock when a 1 is shifted in from the low word and kMulDivSubtract more when it subtracts.
// Exact for operands other than INT32_MIN.
constexpr uint64_t kMulDivBase = 612;
constexpr uint64_t kMulDivNegativeDivisor = 3;
constexpr uint64_t kMulDivNegateZero = 29;       // a negative-signed product that is 0
constexpr uint64_t kMulDivNegate = 62;           // the product negated, divisor positive
constexpr uint64_t kMulDivNegateBoth = 56;       // the product negated, divisor negative
constexpr uint64_t kMulDivNegateCarry = 4;       // ... with a zero low word
constexpr uint64_t kMulDivSubtract = 5;
constexpr uint32_t kMulDivSteps = 32;
constexpr uint64_t kDivideNegative = 35;         // a signed division's negative dividend

// The 32 steps of the firmware's division (0247), the clocks beyond their base
uint64_t DivideSteps(uint32_t& high, uint32_t& low, uint32_t divisor)
{
    uint64_t clocks = 0;
    for (uint32_t step = 0; step < kMulDivSteps; ++step)
    {
        const uint32_t bit = low >> 31;
        high = (high << 1) | bit;
        low <<= 1;
        clocks += bit;
        if (high >= divisor)
        {
            high -= divisor;
            low |= 1;
            clocks += kMulDivSubtract;
        }
    }
    return clocks;
}

uint64_t FirmwareDivisionClocks(uint64_t dividend, uint32_t divisor)
{
    uint32_t high = static_cast<uint32_t>(dividend >> 32), low = static_cast<uint32_t>(dividend);
    return DivideSteps(high, low, divisor);
}

uint64_t FirmwareSignedDivisionClocks(int32_t dividend, uint32_t divisor)
{
    // A negative dividend: its magnitude divided, the sign put back on the quotient
    // (measured over REG_CLOCK past 2^31 in CMD_CALIBRATE's pulse).
    const uint32_t magnitude = dividend < 0 ? 0u - static_cast<uint32_t>(dividend) : static_cast<uint32_t>(dividend);
    return (dividend < 0 ? kDivideNegative : 0) + FirmwareDivisionClocks(magnitude, divisor);
}

FirmwareMulDiv FirmwareMulDivRun(int32_t a, int32_t b, int32_t c)
{
    const uint64_t product = static_cast<uint64_t>(std::llabs(static_cast<int64_t>(a) * b));
    const uint32_t divisor = static_cast<uint32_t>(std::llabs(static_cast<int64_t>(c)));
    uint32_t high = static_cast<uint32_t>(product >> 32), low = static_cast<uint32_t>(product);
    // When the quotient does not fit in 32 bits the steps keep its low bits wrongly; the
    // firmware's result is what they leave.
    uint64_t clocks = kMulDivBase + DivideSteps(high, low, divisor);
    if (c < 0)
        clocks += kMulDivNegativeDivisor;
    if ((a < 0) != (b < 0))
    {
        if (product == 0)
            clocks += kMulDivNegateZero;
        else
            clocks += (c < 0 ? kMulDivNegateBoth : kMulDivNegate) +
                      (static_cast<uint32_t>(product) == 0 ? kMulDivNegateCarry : 0);
    }
    // The sign is the product's: a zero product counts as positive whatever a and b are
    // (it only shows when dividing by zero, which gives all ones).
    const bool negative = (static_cast<int64_t>(a) * b < 0) != (c < 0);
    return FirmwareMulDiv{static_cast<int32_t>(negative ? 0u - low : low), clocks};
}

// CMD_GRADIENT: the firmware solves the bitmap transform through three points with the
// ramp coordinates (the two given and the first turned a quarter about the second), its
// muldiv(n, 256, det) for each term. Before the translation terms it halves the
// determinant and the x coordinates until the determinant is within kGradientDetLimit,
// which loses precision for long gradients. A colour pass (rising, falling) costs more.
constexpr uint64_t kGradient = 2492;
constexpr uint64_t kGradientHalving = 70;
constexpr uint64_t kGradientPass = 123;
constexpr int32_t kGradientDetLimit = 0x100000;
constexpr int32_t kGradientScale = 256;
constexpr int32_t kRampLeft = 128, kRampRight = 384; // texel u at the two points, x 1/256

namespace
{
uint32_t Wrap(int64_t v)
{
    return static_cast<uint32_t>(v);
}
int32_t Signed(uint32_t v)
{
    return static_cast<int32_t>(v);
}
} // namespace

FirmwareGradient FirmwareGradientRun(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    constexpr int kPoints = 3;
    const int32_t dx = x1 - x0, dy = y1 - y0;
    int32_t px[kPoints] = {x0, x1, x0 - dy};
    const int32_t py[kPoints] = {y0, y1, y0 + dx};
    const int32_t u[kPoints] = {kRampLeft, kRampRight, kRampLeft};
    const auto next = [&](int i, int k) { return (i + k) % kPoints; };
    uint32_t det = 0, numA = 0, numB = 0;
    for (int i = 0; i < kPoints; ++i)
    {
        det += Wrap(int64_t{px[i]}) * Wrap(int64_t{py[next(i, 2)]} - py[next(i, 1)]);
        numA += Wrap(int64_t{py[i]}) * Wrap(int64_t{u[next(i, 1)]} - u[next(i, 2)]);
        numB += Wrap(int64_t{px[i]}) * Wrap(int64_t{u[next(i, 2)]} - u[next(i, 1)]);
    }
    FirmwareGradient g{};
    int32_t d = Signed(det);
    const FirmwareMulDiv a = FirmwareMulDivRun(Signed(numA), kGradientScale, d);
    const FirmwareMulDiv b = FirmwareMulDivRun(Signed(numB), kGradientScale, d);
    const FirmwareMulDiv zero = FirmwareMulDivRun(0, kGradientScale, d);
    g.a = a.value;
    g.b = b.value;
    g.d = g.e = zero.value;
    g.clocks = kGradient + a.clocks + b.clocks + 2 * zero.clocks;
    while (d > kGradientDetLimit || d < -kGradientDetLimit)
    {
        d >>= 1;
        for (int32_t& x : px)
            x >>= 1;
        g.clocks += kGradientHalving;
    }
    uint32_t numC = 0;
    for (int i = 0; i < kPoints; ++i)
        numC += Wrap(int64_t{px[i]}) * (Wrap(int64_t{py[next(i, 2)]}) * Wrap(int64_t{u[next(i, 1)]}) -
                                       Wrap(int64_t{py[next(i, 1)]}) * Wrap(int64_t{u[next(i, 2)]}));
    const FirmwareMulDiv c = FirmwareMulDivRun(Signed(numC), kGradientScale, d);
    const FirmwareMulDiv zeroF = FirmwareMulDivRun(0, kGradientScale, d);
    g.c = c.value;
    g.f = zeroF.value;
    g.clocks += c.clocks + zeroF.clocks;
    return g;
}

uint64_t FirmwareGradientPassClocks(uint32_t passes)
{
    return kGradientPass * passes;
}

// CMD_PROGRESS, CMD_SLIDER, CMD_SCROLLBAR: a fixed part by orientation and OPT_FLAT, the
// line width worked out with muldiv(2 x thickness, n, d), and one muldiv per position
// along the bar (charged by the widget, which uses the values).
struct BarCost
{
    uint64_t base;
    int64_t vertical;     // a bar higher than wide
    uint64_t flat;        // OPT_FLAT: no highlight and shadow lines, taken off
    int32_t widthNumerator, widthDenominator;
};
constexpr BarCost kProgressCost{1136, 6, 317, 28, 8};
constexpr BarCost kSliderCost{1500, 6, 496, 28, 8};
constexpr BarCost kScrollbarCost{1557, -2, 634, 44, 16};
constexpr int32_t kBarWidthFactor = 2;

uint64_t FirmwareBarClocks(uint32_t command, bool horizontal, bool flat, int32_t thickness)
{
    const BarCost& cost = command == kCmdScrollbar ? kScrollbarCost : command == kCmdSlider ? kSliderCost : kProgressCost;
    const uint64_t clocks = cost.base + static_cast<uint64_t>(horizontal ? 0 : cost.vertical) - (flat ? cost.flat : 0);
    return clocks + FirmwareMulDivRun(kBarWidthFactor * thickness, cost.widthNumerator, cost.widthDenominator).clocks;
}

// CMD_TEXT: a fixed part, each word of the string read, each character drawn (more when it
// is out of VERTEX2II range and goes as CELL + VERTEX2F), and the width measured first for
// OPT_CENTERX (which wins) or OPT_RIGHTX.
constexpr uint64_t kTextBase = 369;
constexpr uint64_t kTextStringWord = 39;
constexpr uint64_t kTextChar = 141;
constexpr uint64_t kTextCharOutside = 22;
constexpr uint64_t kTextCenterX = 71;
constexpr uint64_t kTextRightX = 68;
constexpr uint64_t kTextMeasureChar = 27;
constexpr uint64_t kTextCenterY = 8;
constexpr uint32_t kOptionCenterX = 512, kOptionCenterY = 1024, kOptionRightX = 2048;

uint64_t FirmwareTextClocks(uint32_t length, uint32_t options, uint32_t glyphsOutside)
{
    uint64_t clocks = kTextBase + kTextStringWord * CeilDiv(length + 1, kRingWordBytes) + kTextChar * length +
                      kTextCharOutside * glyphsOutside;
    if (options & kOptionCenterX)
        clocks += kTextCenterX + kTextMeasureChar * length;
    else if (options & kOptionRightX)
        clocks += kTextRightX + kTextMeasureChar * length;
    if (options & kOptionCenterY)
        clocks += kTextCenterY;
    return clocks;
}

constexpr uint32_t kStringWordBytes = 4;

// CMD_BUTTON: a fixed part, each string word, each character (drawn twice, the shadow
// and the label, unless OPT_FLAT).
constexpr uint64_t kButtonBase = 2632;
constexpr uint64_t kButtonChar = 322;
constexpr uint64_t kButtonFlatBase = 1024;
constexpr uint64_t kButtonFlatChar = 168;

uint64_t FirmwareButtonClocks(bool flat, uint32_t length, uint32_t glyphsOutside)
{
    const uint64_t words = length / kStringWordBytes + 1; // with the terminating 0
    return (flat ? kButtonFlatBase + kButtonFlatChar * length : kButtonBase + kButtonChar * length) +
           kTextStringWord * words + kTextCharOutside * glyphsOutside;
}

// CMD_KEYS: a fixed part (more with OPT_CENTER), each key, each key that is the pressed
// one (cheaper when 3D: no highlight and shadow, dearer when flat), each string word; the
// caller adds the muldiv of the key pitch.
constexpr uint64_t kKeysBase = 2093;
constexpr uint64_t kKeysFlatBase = 904;
constexpr uint64_t kKeysCentered = 15;
constexpr uint64_t kKeysKey = 941;
constexpr uint64_t kKeysFlatKey = 421;
constexpr int64_t kKeysPressed = -243;
constexpr int64_t kKeysFlatPressed = 123;

uint64_t FirmwareKeysClocks(bool flat, bool centered, uint32_t length, uint32_t pressedKeys, uint32_t glyphsOutside)
{
    const uint64_t words = length / kStringWordBytes + 1; // with the terminating 0
    const int64_t clocks = static_cast<int64_t>((flat ? kKeysFlatBase : kKeysBase) + (centered ? kKeysCentered : 0) +
                                                (flat ? kKeysFlatKey : kKeysKey) * length + kTextStringWord * words +
                                                kTextCharOutside * glyphsOutside) +
                           (flat ? kKeysFlatPressed : kKeysPressed) * pressedKeys;
    return static_cast<uint64_t>(clocks);
}

// CMD_DIAL: a fixed part, smaller with OPT_FLAT (no shadow mark); the caller adds the sine
// lookups of the marks.
constexpr uint64_t kDial = 1439;
constexpr uint64_t kDialFlat = 887;

uint64_t FirmwareDialClocks(bool flat)
{
    return flat ? kDialFlat : kDial;
}

// CMD_GAUGE: a fixed part and one for each part drawn (the face, smaller with OPT_FLAT; the
// ticks, plus each tick; the needle); the caller adds the muldivs (the tick step, the
// needle's turn) and the sine lookups.
constexpr uint64_t kGauge = 354;
constexpr uint64_t kGaugeBack = 421;
constexpr uint64_t kGaugeFlatBack = 242;
constexpr uint64_t kGaugeTicks = 180;
constexpr uint64_t kGaugeMinorTick = 315;
constexpr uint64_t kGaugeMajorTick = 317;
constexpr uint64_t kGaugePointer = 1007;
constexpr uint32_t kOptionFlat = 0x100, kOptionNoBack = 0x1000, kOptionNoTicks = 0x2000, kOptionNoPointer = 0x4000;

uint64_t FirmwareGaugeClocks(uint32_t options)
{
    uint64_t clocks = kGauge;
    if (!(options & kOptionNoBack))
        clocks += (options & kOptionFlat) ? kGaugeFlatBack : kGaugeBack;
    if (!(options & kOptionNoTicks))
        clocks += kGaugeTicks;
    if (!(options & kOptionNoPointer))
        clocks += kGaugePointer;
    return clocks;
}

// Waits inside the widgets: the clocks gone when the firmware reads the parameter, or left
// after it
constexpr uint64_t kBarOptionsGone = 291, kBarOptionsVertical = 6;
constexpr uint64_t kProgressRangeTail = 204;
constexpr uint64_t kSliderRangeTail = 559, kSliderRangeFlat = 179;
constexpr uint64_t kScrollbarRangeTail = 611, kScrollbarRangeHorizontal = 8, kScrollbarRangeFlat = 317;
constexpr uint64_t kDialValueGone = 517, kDialValueFlat = 179;
constexpr uint64_t kGaugeTicksGone = 204;
constexpr uint64_t kGaugeValueTail = 1095, kGaugeValueTailNoPointer = 90;

uint64_t FirmwareBarResumeGone(bool horizontal)
{
    return kBarOptionsGone + (horizontal ? 0 : kBarOptionsVertical);
}

uint64_t FirmwareBarResumeTail(uint32_t command, bool horizontal, bool flat)
{
    if (command == kCmdSlider)
        return kSliderRangeTail - (flat ? kSliderRangeFlat : 0);
    if (command == kCmdScrollbar)
        return kScrollbarRangeTail + (horizontal ? kScrollbarRangeHorizontal : 0) - (flat ? kScrollbarRangeFlat : 0);
    return kProgressRangeTail;
}

uint64_t FirmwareDialResumeGone(bool flat)
{
    return kDialValueGone - (flat ? kDialValueFlat : 0);
}

uint64_t FirmwareGaugeResumeGone(uint32_t options)
{
    uint64_t gone = kGaugeTicksGone;
    if (!(options & kOptionNoBack))
        gone += (options & kOptionFlat) ? kGaugeFlatBack : kGaugeBack;
    return gone;
}

uint64_t FirmwareGaugeValueResumeTail(bool pointer)
{
    return pointer ? kGaugeValueTail : kGaugeValueTailNoPointer;
}

uint64_t FirmwareGaugeTickClocks(uint32_t minorTicks, uint32_t majorTicks)
{
    return kGaugeMinorTick * minorTicks + kGaugeMajorTick * majorTicks;
}

// CMD_CLOCK: a fixed part and one for each part drawn (the face, smaller with OPT_FLAT; the
// twelve dots; the seconds hand; the other two hands); the caller adds a muldiv and the
// sine lookups for each dot and hand.
constexpr uint64_t kClock = 429;
constexpr uint64_t kClockBack = 394;
constexpr uint64_t kClockFlatBack = 215;
constexpr uint64_t kClockTicks = 1781;
constexpr uint64_t kClockSeconds = 229;
constexpr uint64_t kClockHands = 457;
constexpr uint32_t kOptionNoSeconds = 0x8000, kOptionNoHands = 0x4000;

uint64_t FirmwareClockClocks(uint32_t options)
{
    uint64_t clocks = kClock;
    if (!(options & kOptionNoBack))
        clocks += (options & kOptionFlat) ? kClockFlatBack : kClockBack;
    if (!(options & kOptionNoTicks))
        clocks += kClockTicks;
    if (!(options & kOptionNoSeconds))
        clocks += kClockSeconds;
    if (!(options & kOptionNoHands))
        clocks += kClockHands;
    return clocks;
}

// CMD_TOGGLE: a fixed part (less with OPT_FLAT), each word of the string read, each
// character of the labels drawn; with a 0xFF the off label's characters cost less than
// the on label's, without one each character is drawn as both labels.
constexpr uint64_t kToggleBase = 2105;
constexpr uint64_t kToggleUnseparated = 2069;
constexpr uint64_t kToggleFlat = 496;
constexpr uint64_t kToggleOffChar = 160;
constexpr uint64_t kToggleOnChar = 168;
constexpr uint64_t kToggleBothChar = 314;

uint64_t FirmwareToggleClocks(bool flat, bool separated, uint32_t length, uint32_t offLength, uint32_t onLength,
                              uint32_t glyphsOutside)
{
    const uint64_t words = length / kStringWordBytes + 1; // with the terminating 0
    uint64_t clocks = (separated ? kToggleBase + kToggleOffChar * offLength + kToggleOnChar * onLength
                                 : kToggleUnseparated + kToggleBothChar * length) +
                      kTextStringWord * words + kTextCharOutside * glyphsOutside;
    return clocks - (flat ? kToggleFlat : 0);
}

// CMD_NUMBER: a digit per division of the magnitude by the base, whose steps cost one clock
// per 1 bit of the dividend and kNumberQuotientBit per 1 bit of the quotient; then the
// characters as CMD_TEXT draws them (without a string in the ring).
constexpr uint64_t kNumberBase = 435;
constexpr uint64_t kNumberDigit = 1265;          // with its character
constexpr uint64_t kNumberQuotientBit = 5;
constexpr uint64_t kNumberWidth = 1;             // a width in the options
constexpr uint64_t kNumberSigned = 10;           // OPT_SIGNED
constexpr uint64_t kNumberNegative = 168;        // ... a negative value: negated, '-' drawn
constexpr uint32_t kOptionSigned = 256, kOptionWidthMask = 0x3F;
constexpr uint32_t kOptionMediafifo = 16; // CMD_LOADIMAGE

uint64_t FirmwareDigitClocks(uint32_t magnitude, uint32_t base)
{
    return kNumberDigit + static_cast<uint64_t>(std::bitset<32>(magnitude).count()) +
           kNumberQuotientBit * std::bitset<32>(magnitude / base).count();
}

uint64_t FirmwareNumberClocks(uint64_t digitClocks, uint32_t options, uint32_t length, uint32_t glyphsOutside,
                              bool negative)
{
    uint64_t clocks = kNumberBase + digitClocks + kTextCharOutside * glyphsOutside;
    if (options & kOptionWidthMask)
        clocks += kNumberWidth;
    if (options & kOptionSigned)
        clocks += kNumberSigned + (negative ? kNumberNegative : 0);
    if (options & kOptionCenterX)
        clocks += kTextCenterX + kTextMeasureChar * length;
    else if (options & kOptionRightX)
        clocks += kTextRightX + kTextMeasureChar * length;
    if (options & kOptionCenterY)
        clocks += kTextCenterY;
    return clocks;
}

// CMD_SPINNER by style (circle, line, clock, orbit): the command, and the animation hook in
// each poll while it runs. Both work out the frame's REG_MACRO values, which costs by the
// frame: the sine lookups of the circle's and the clock's angle, and for the line the
// signed division of frames / 16 by the 5 dots (as NUMBER's digits, more when negative).
// Every length is muldiv(percent, screen side, 100): the command's for its list, one more
// for the frame.
constexpr uint64_t kSpinnerCommand[] = {1746, 800, 941, 720};
constexpr uint64_t kSpinnerHook[] = {177, 678, 148, 133};
constexpr int32_t kSpinnerFramePercent[] = {150, 110, 150, 70};
constexpr int32_t kSpinnerListPercents[][4] = {{50, 150, 0, 0}, {50, 110, 0, 0}, {200, 16, 10, 0}, {54, 55, 0, 0}};
constexpr uint32_t kSpinnerListRepeats[][4] = {{1, 8, 0, 0}, {1, 5, 0, 0}, {1, 1, 1, 0}, {1, 1, 0, 0}};
constexpr int32_t kPercent = 100;
constexpr uint32_t kRotateSwapsSides = 2;
using FirmwareClocks::kSwappedSide;

int32_t SpinnerSide(const EveChip& chip)
{
    return static_cast<int32_t>((RegGet(chip, Reg::Rotate) & kRotateSwapsSides) ? RegGet(chip, Reg::Hsize)
                                                                                  : RegGet(chip, Reg::Vsize));
}

// A length: the muldiv, a clock more when REG_ROTATE swaps the sides.
uint64_t SpinnerLengthClocks(const EveChip& chip, int32_t percent)
{
    const uint64_t swapped = (RegGet(chip, Reg::Rotate) & kRotateSwapsSides) ? kSwappedSide : 0;
    return FirmwareMulDivRun(percent, SpinnerSide(chip), kPercent).clocks + swapped;
}

uint64_t SpinnerListClocks(const EveChip& chip, uint32_t style)
{
    uint64_t clocks = 0;
    for (size_t k = 0; k < 4; ++k)
        clocks += kSpinnerListRepeats[style][k] * (kSpinnerListRepeats[style][k] ? SpinnerLengthClocks(chip, kSpinnerListPercents[style][k]) : 0);
    return clocks;
}
constexpr uint64_t kSpinnerLineNegative = 35;
constexpr uint64_t kDivideSubtract = 5;
constexpr uint32_t kSpinnerStyles = 4;
constexpr uint32_t kSpinnerLineShift = 4, kSpinnerLineDots = 5;
constexpr uint32_t kSpinnerCircleShift = 4, kSpinnerCircleMask = 0x380;
constexpr int32_t kSpinnerClockTurn = -8;

uint64_t SpinnerFrameClocks(uint32_t style, uint32_t frames)
{
    switch (style)
    {
    case 0:
    {
        const int32_t angle = static_cast<int32_t>((~(frames >> 1) << kSpinnerCircleShift) & kSpinnerCircleMask);
        return SineLookupClocks(angle) + SineLookupClocks(angle + kSineQuarter);
    }
    case 1:
    {
        const int32_t step = static_cast<int32_t>(frames) >> kSpinnerLineShift;
        const uint32_t magnitude = step < 0 ? 0u - static_cast<uint32_t>(step) : static_cast<uint32_t>(step);
        return static_cast<uint64_t>(std::bitset<32>(magnitude).count()) +
               kDivideSubtract * std::bitset<32>(magnitude / kSpinnerLineDots).count() +
               (step < 0 ? kSpinnerLineNegative : 0);
    }
    case 2:
    {
        const int32_t angle = static_cast<int32_t>(frames * static_cast<uint32_t>(kSpinnerClockTurn));
        return SineLookupClocks(angle) + SineLookupClocks(angle + kSineQuarter);
    }
    default:
        return 0;
    }
}

// CMD_SCREENSAVER's hook: the turn of each axis (a muldiv) and its sine
constexpr uint64_t kScreensaverHook = 150;
constexpr uint64_t kScreensaverCommand = 78; // and the hook once
constexpr uint64_t kScreensaverAxes = 2;

uint64_t ScreensaverHookClocks(const EveChip& chip)
{
    const int32_t frames = static_cast<int32_t>(RegGet(chip, Reg::Frames));
    const FirmwareMulDiv x = FirmwareMulDivRun(frames, kScreensaverXRate, kScreensaverXPeriod);
    const FirmwareMulDiv y = FirmwareMulDivRun(frames, kScreensaverYRate, kScreensaverYPeriod);
    // Each side read through the swap when REG_ROTATE swaps them
    const uint64_t swapped = (RegGet(chip, Reg::Rotate) & kRotateSwapsSides) ? kScreensaverAxes * kSwappedSide : 0;
    return kScreensaverHook + swapped + x.clocks + y.clocks + SineLookupClocks(x.value) + SineLookupClocks(y.value);
}

// CMD_SKETCH / CMD_CSKETCH and their hook. A new position in points: L1 sets a bit or
// not, L8 adds to each of five bytes inside the bitmap. The line hook draws the way from the
// last position in steps of a point each (L1 sets a bit, L8 adds five bytes).
constexpr uint64_t kSketchLineCommand = 255, kSketchPointsCommand = 240, kCsketchCommand = 239;
constexpr uint32_t kTouchConfigResistive = 0x8000; // REG_TOUCH_CONFIG: CMD_SKETCH draws points
constexpr uint64_t kSketchLineHook = 33, kSketchPointsHook = 15;
constexpr uint64_t kSketchL1Miss = 81, kSketchL1Set = 112;
constexpr uint64_t kSketchL8Point = 416, kSketchL8Byte = 15;
constexpr uint64_t kSketchLineDrawn = 63, kSketchLineRated = 21;
constexpr uint64_t kSketchLineStep = 192, kSketchLineL8Step = 335, kSketchLineL1Set = 31;

uint64_t FirmwareSnapshotLineClocks(uint32_t to, uint32_t from, uint32_t bytes)
{
    return kSnapshotLine + CopyClocks(kNoBase, to, from, bytes);
}

uint64_t FirmwareSketchHookClocks(bool line, bool changed, bool l8, uint32_t written)
{
    if (line)
        return kSketchLineHook;
    if (!changed)
        return kSketchPointsHook;
    if (l8)
        return kSketchL8Point + kSketchL8Byte * written;
    return written != 0 ? kSketchL1Set : kSketchL1Miss;
}

uint64_t FirmwareSketchLineClocks(const FirmwareSketchLine& line)
{
    const uint64_t rated = line.rated ? kSketchLineRated + line.mulDivClocks : 0;
    const uint64_t points = line.l8 ? kSketchLineL8Step * line.steps + kSketchL8Byte * line.written
                                    : kSketchLineL1Set * line.written;
    return kSketchLineDrawn + rated + kSketchLineStep * line.steps + points;
}

// The firmware's idle loop after a command's end: it looks at REG_CMD_WRITE after 11 and 19
// clocks, after 63 and the hook, then once a round (the hook and 36 clocks). From the look that
// sees new words to the command's start: a little shorter from the first, longer from the
// second, than the steady rounds'. A command's own cost counts from the end of the first look.
constexpr uint64_t kIdleFirstLook = 11, kIdleSecondLook = 19, kIdleThirdLook = 63, kIdleRound = 36;
constexpr int64_t kIdleFirstLookStart = -11, kIdleSecondLookStart = 1, kIdleLookStart = -2;
constexpr uint32_t kIdleCountedLook = 3; // a look past the second: the rounds' phase

int64_t FirmwareWakeClocks(int64_t since, uint64_t firstHook, uint64_t loopHook, uint64_t hook)
{
    const auto wait = [&](int64_t look) { return look - since; };
    if (since < static_cast<int64_t>(kIdleFirstLook))
        return wait(kIdleFirstLook) + kIdleFirstLookStart;
    if (since < static_cast<int64_t>(kIdleSecondLook))
        return wait(kIdleSecondLook) + kIdleSecondLookStart;
    const int64_t third = static_cast<int64_t>(kIdleThirdLook + firstHook);
    if (since < third)
        return wait(third) + kIdleLookStart;
    // the round the word came in runs the hook as it is now
    const int64_t round = static_cast<int64_t>(kIdleRound + loopHook);
    const int64_t look = third + (1 + (since - third) / round) * round;
    return wait(look) + static_cast<int64_t>(hook) - static_cast<int64_t>(loopHook) + kIdleLookStart;
}

// A parameter's wait loop begins after the command's work before it and the wake's part
constexpr int64_t kWaitLoopAfterWork = static_cast<int64_t>(kIdleRound) + kIdleLookStart;

// A stream's wait loop: its first look sees a word that came at its own clock (the idle
// loop's first look sees one that came a clock before it)
constexpr int64_t kStreamFirstLook = static_cast<int64_t>(kIdleFirstLook) - 1;
constexpr uint64_t kJustPastALook = 1;

bool FirmwareStreamLate(const EveChip& chip, uint64_t waited, uint64_t charged, bool idleLooks, uint64_t& late)
{
    if (chip.waitLoopKnown)
    {
        // Stopped where it counts the firmware waiting, just past a look of its loop (the
        // idle loop's third, kStreamFirstLook clocks into it the first): the word comes then
        late = idleLooks ? FirmwareWaitCountedClocks(chip) - static_cast<uint64_t>(kStreamFirstLook) : kJustPastALook;
        return true;
    }
    if (waited < charged)
        return false;
    late = waited - charged;
    return true;
}

uint64_t FirmwareStreamWaitClocks(uint64_t late, uint64_t hook, uint64_t exit)
{
    const int64_t clocks = FirmwareWakeClocks(static_cast<int64_t>(late) + kStreamFirstLook, hook, hook, hook) +
                           static_cast<int64_t>(exit) - kWaitLoopAfterWork;
    return clocks > 0 ? static_cast<uint64_t>(clocks) : 0;
}

// The waits whose loop begins kWaitLoopEarly clocks sooner (with the same work after the
// word): a widget's point or size (x|y, w|h) and a result's slot. Bit n: parameter n.
struct EarlyWaitLoop
{
    uint32_t command;
    uint32_t params;
};
constexpr uint64_t kWaitLoopEarly = 20;
constexpr EarlyWaitLoop kEarlyWaitLoops[] = {
    {kCmdProgress, 0b11},  {kCmdSlider, 0b11},    {kCmdScrollbar, 0b11}, {kCmdButton, 0b11},
    {kCmdKeys, 0b11},      {kCmdDial, 0b1},       {kCmdGauge, 0b1},      {kCmdClock, 0b1},
    {kCmdToggle, 0b1},     {kCmdText, 0b1},       {kCmdNumber, 0b1},     {kCmdSketch, 0b1},
    {kCmdCsketch, 0b1},    {kCmdGradient, 0b101}, {kCmdGetprops, 0b111}, {kCmdGetptr, 0b1},
    {kCmdGetmatrix, 0b111111}, {kCmdRegread, 0b10}, {kCmdMemcrc, 0b100},
};

uint64_t FirmwareWaitLoopEarly(uint32_t command, uint32_t paramsRead)
{
    for (const EarlyWaitLoop& e : kEarlyWaitLoops)
        if (e.command == command)
            return paramsRead < 32 && ((e.params >> paramsRead) & 1u) ? kWaitLoopEarly : 0;
    return 0;
}

uint64_t FirmwareWaitLoopHook(const EveChip& chip, uint32_t command)
{
    // The first CMD_TRACK has made the tracker table its wait loop polls
    const bool tracking = command == kCmdTrack && chip.state.timing.trackerReady == 0;
    return FirmwarePollClocksAsIs(chip) + (tracking ? TrackerFirstPollClocks(chip) : 0);
}

// The list words a command has stored when it waits for a parameter, by parameters read
// (`flatWords` once its options say flat: `flatMask` in the parameter `optionsWord`, shifted
// by `optionsShift`); a string's later words as its first. Their stores take the firmware's
// longer path at 0x1000 and up (FirmwareClocks::kListSlowStore): before the wait.
struct StoresBeforeWait
{
    uint32_t command;
    uint32_t count;
    uint8_t words[6];
    uint8_t flatWords[6];
    uint32_t optionsWord, optionsShift, flatMask;
    bool string; // the last count holds for the string's later words
};
constexpr uint32_t kNoOptions = 0xFF;
constexpr StoresBeforeWait kStoresBeforeWait[] = {
    {kCmdSetbitmap, 3, {0, 1, 1}, {0, 1, 1}, kNoOptions, 0, 0, false},
    {kCmdRomfont, 2, {0, 1}, {0, 1}, kNoOptions, 0, 0, false},
    {kCmdSetfont2, 3, {0, 1, 1}, {0, 1, 1}, kNoOptions, 0, 0, false},
    {kCmdText, 3, {2, 2, 3}, {2, 2, 3}, kNoOptions, 0, 0, true},
    {kCmdButton, 4, {2, 2, 2, 36}, {2, 2, 2, 8}, 2, 16, kOptionFlat, true},
    {kCmdNumber, 3, {2, 2, 3}, {2, 2, 3}, kNoOptions, 0, 0, false},
    {kCmdProgress, 4, {2, 2, 4, 17}, {2, 2, 4, 11}, 2, 0, kOptionFlat, false},
    {kCmdSlider, 4, {2, 2, 4, 17}, {2, 2, 4, 11}, 2, 0, kOptionFlat, false},
    {kCmdScrollbar, 4, {2, 2, 4, 17}, {2, 2, 4, 11}, 2, 0, kOptionFlat, false},
    {kCmdGradient, 4, {1, 1, 1, 1}, {1, 1, 1, 1}, kNoOptions, 0, 0, false},
    {kCmdKeys, 4, {3, 3, 3, 16}, {3, 3, 3, 3}, 2, 16, kOptionFlat, true},
    {kCmdToggle, 4, {0, 0, 5, 21}, {0, 0, 5, 15}, 2, 0, kOptionFlat, true},
    {kCmdDial, 3, {0, 0, 10}, {0, 0, 10}, kNoOptions, 0, 0, false},
    // (a gauge without its 3D back draws its ticks' setup before it reads them)
    {kCmdGauge, 4, {0, 0, 14, 20}, {0, 0, 14, 56}, 2, 0, kOptionFlat | kOptionNoBack, false},
};

uint32_t ListWordsBeforeWait(uint32_t command, uint32_t paramsRead, const uint32_t* params)
{
    for (const StoresBeforeWait& s : kStoresBeforeWait)
    {
        if (s.command != command)
            continue;
        if (paramsRead >= s.count && !s.string)
            return 0;
        const uint32_t i = std::min(paramsRead, s.count - 1);
        const bool flat = s.optionsWord != kNoOptions && paramsRead > s.optionsWord &&
                          ((params[s.optionsWord] >> s.optionsShift) & s.flatMask) != 0;
        return flat ? s.flatWords[i] : s.words[i];
    }
    return 0;
}

uint64_t FirmwareStoresBeforeWait(const EveChip& chip, uint32_t command, uint32_t paramsRead, const uint32_t* params,
                                  uint32_t& words)
{
    words = ListWordsBeforeWait(command, paramsRead, params);
    uint64_t clocks = 0;
    const uint32_t cmdDl = RegGet(chip, Reg::CmdDl);
    for (uint32_t i = 0; i < words; ++i)
    {
        const uint32_t at = cmdDl + kRingWordBytes * i;
        if ((at & FirmwareClocks::kListSlowStoreMask) != 0)
            clocks += at + kRingWordBytes >= kRamDlSize ? FirmwareClocks::kListLastStore : FirmwareClocks::kListSlowStore;
    }
    return clocks;
}

// CMD_INFLATE and CMD_LOADIMAGE take the last output's end for a negative pointer
constexpr uint64_t kNegativePointer = 5;

uint64_t NegativePointerClocks(uint32_t pointer)
{
    return OutputPointer(pointer, 0) != pointer ? kNegativePointer : 0;
}

// CMD_LOADIMAGE takes it as it reads the pointer, before it waits for its options
uint64_t NegativePointerGone(uint32_t command, uint32_t paramsRead, const uint32_t* params)
{
    return command == kCmdLoadimage && paramsRead >= 1 ? NegativePointerClocks(params[0]) : 0;
}

uint64_t FirmwareWaitLoopAfterWork(const EveChip& chip, uint32_t command, uint32_t paramsRead)
{
    uint64_t gone = FirmwareResumeGone(command, paramsRead);
    if (command == kCmdTrack && paramsRead < kTrackParameters)
    {
        // The first one clears the tracker table first
        const bool ready = !TrackIsFirst(chip);
        gone = (ready ? kTrack : kTrackFirst) - kTrackResumeLeft[paramsRead];
    }
    if (command == kCmdSnapshot2 && gone != 0 && RegGet(chip, Reg::Pclk) != 0)
        gone += kSnapshot2ScanWait; // the scan's wait comes before its parameters are read
    // Its list stores before the wait (the parameters read: in the ring, or the command's own
    // once it has begun)
    uint32_t params[kCoproMaxParams] = {};
    const CoproState& c = chip.state.copro;
    for (uint32_t i = 0; i < std::min(paramsRead, kCoproMaxParams); ++i)
        params[i] = c.command == command ? c.params[i] : RingWordAt(chip, 1 + i);
    uint32_t words = 0;
    if (gone != 0)
        gone += FirmwareStoresBeforeWait(chip, command, paramsRead, params, words) +
                NegativePointerGone(command, paramsRead, params);
    return gone != 0 ? gone + static_cast<uint64_t>(kWaitLoopAfterWork) : 0;
}

uint64_t FirmwareWaitCountedClocks(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const CoproTimingState& t = chip.state.timing;
    const uint64_t hook = chip.waitLoopAfter != 0 ? FirmwareWaitLoopHook(chip, chip.waitCommand) : FirmwarePollClocksAsIs(chip);
    const int64_t loop = c.command == kCmdMemwrite && t.stall == kMemwriteDataWait
                             ? MemwriteWaitLoop(MemwriteWordClocks(c, c.done == 0))
                             : 0; // a parameter's: EveChip::waitLoopSince is its loop's beginning
    return static_cast<uint64_t>(loop) + FirmwareIdleLookClocks(kIdleCountedLook, hook, hook);
}

uint64_t FirmwareIdleLookClocks(uint32_t look, uint64_t firstHook, uint64_t loopHook)
{
    if (look <= 1)
        return kIdleFirstLook;
    if (look == 2)
        return kIdleSecondLook;
    return kIdleThirdLook + firstHook + (look - 3) * (kIdleRound + loopHook);
}

uint64_t FirmwareIdleCountedClocks(uint64_t firstHook)
{
    return kIdleThirdLook + firstHook;
}

void FirmwareIdleHookChanged(EveChip& chip, int64_t thisRound, int64_t later)
{
    CoproTimingState& t = chip.state.timing;
    const auto shifted = [](uint64_t hook, int64_t by) {
        const int64_t v = static_cast<int64_t>(hook) + by;
        return v > 0 ? static_cast<uint64_t>(v) : 0;
    };
    const int64_t since = static_cast<int64_t>(chip.state.totalClocks - t.idleSince);
    const int64_t third = static_cast<int64_t>(kIdleThirdLook + t.idleFirstHook);
    if (since < third)
    {
        // Still in the first round: it and the later ones run the new hook
        t.idleFirstHook = shifted(t.idleFirstHook, thisRound);
        t.idleLoopHook = shifted(t.idleLoopHook, later);
        return;
    }
    // The look ending this round comes later; the loop is taken to begin anew so that it
    // is its third look, with the new round after it
    const int64_t round = static_cast<int64_t>(kIdleRound + t.idleLoopHook);
    const int64_t look = third + (1 + (since - third) / round) * round + thisRound;
    t.idleLoopHook = shifted(t.idleLoopHook, later);
    t.idleFirstHook = t.idleLoopHook;
    t.idleSince = t.idleSince + static_cast<uint64_t>(look) - (kIdleThirdLook + t.idleFirstHook);
}

// The idle loop's round looks at REG_CLOCK for the timer this many clocks after its look at
// REG_CMD_WRITE
constexpr int64_t kIdleTimerLook = 29;

uint64_t FirmwareTimerDueClocks()
{
    return kDlstartTimerDue;
}

bool FirmwareWakeSeesTimer(const EveChip& chip)
{
    if (!chip.state.timer.armed)
        return false;
    const uint64_t left = TimerClocksLeft(chip);
    const CoproTimingState& t = chip.state.timing;
    const int64_t since = static_cast<int64_t>(chip.state.totalClocks - t.idleSince);
    const int64_t third = static_cast<int64_t>(kIdleThirdLook + t.idleFirstHook);
    if (since < third)
        return left == 0; // the loop's first round: taken as at once
    // This round's look at REG_CLOCK, if still to come (else it found the timer not due)
    const int64_t round = static_cast<int64_t>(kIdleRound + t.idleLoopHook);
    const int64_t look = third + (since - third) / round * round + kIdleTimerLook;
    return since <= look && static_cast<int64_t>(left) <= look - since;
}

uint64_t FirmwareIdleTimerClocks(const EveChip& chip, uint64_t left)
{
    const CoproTimingState& t = chip.state.timing;
    const int64_t since = static_cast<int64_t>(chip.state.totalClocks - t.idleSince);
    const int64_t due = since + static_cast<int64_t>(left);
    const int64_t third = static_cast<int64_t>(kIdleThirdLook + t.idleFirstHook);
    if (due < third)
        return left; // the loop's first round: taken as at once
    const int64_t round = static_cast<int64_t>(kIdleRound + t.idleLoopHook);
    int64_t look = third + (due - third) / round * round + kIdleTimerLook;
    if (look < due)
        look += round;
    return static_cast<uint64_t>(look - since);
}

void FirmwareIdleTimerFired(EveChip& chip)
{
    // The round whose hook sees the timer due raises the interrupt; the later ones look at
    // no timer
    FirmwareIdleHookChanged(chip, static_cast<int64_t>(kDlstartTimerDue), -static_cast<int64_t>(kDlstartTimerArmed));
}

uint64_t AnimationHookClocks(const EveChip& chip)
{
    const uint32_t kind = chip.state.animation.kind;
    if (kind == kAnimationScreensaver)
        return ScreensaverHookClocks(chip);
    if (kind >= kAnimationSpinner && kind < kAnimationSpinner + kSpinnerStyles)
        return kSpinnerHook[kind - kAnimationSpinner] +
               SpinnerFrameClocks(kind - kAnimationSpinner, RegGet(chip, Reg::Frames)) +
               SpinnerLengthClocks(chip, kSpinnerFramePercent[kind - kAnimationSpinner]);
    return 0;
}

// A command that waited for its parameters: the firmware reads them one by one as it works,
// so the part of its cost before the missing one is spent before the rest arrives (and it
// leaves that wait without the wake from idle). By parameters read: the clocks gone, or for
// the commands that write results into the ring (they wait for those words too, after
// their work) the clocks left.
struct ResumeSplit
{
    uint32_t command;
    bool left;          // `clocks` are what is left, not what is gone
    uint32_t count;
    uint16_t clocks[6];
};
constexpr ResumeSplit kResumeSplits[] = {
    {kCmdInterrupt, false, 1, {15}},       {kCmdBgcolor, false, 1, {15}},
    {kCmdFgcolor, false, 1, {15}},         {kCmdGradcolor, false, 1, {15}},
    {kCmdSetbase, false, 1, {15}},         {kCmdSetscratch, false, 1, {15}},
    {kCmdMemset, false, 3, {15, 41, 67}},
    {kCmdMemzero, false, 2, {15, 41}},     {kCmdMemcpy, false, 3, {15, 41, 68}},
    {kCmdAppend, false, 2, {15, 49}},      {kCmdTranslate, false, 2, {15, 41}},
    {kCmdScale, false, 2, {15, 41}},       {kCmdRotate, false, 1, {15}},
    {kCmdSetfont, false, 2, {15, 49}},     {kCmdSetfont2, false, 3, {15, 71, 114}},
    {kCmdRomfont, false, 2, {15, 71}},     {kCmdSetbitmap, false, 3, {15, 73, 112}},
    {kCmdGetprops, true, 3, {149, 109, 69}}, {kCmdGetptr, true, 1, {69}},
    {kCmdGetmatrix, true, 6, {280, 239, 198, 157, 116, 75}},
    {kCmdProgress, false, 2, {77, 127}},   {kCmdSlider, false, 2, {77, 127}},
    {kCmdScrollbar, false, 2, {77, 127}},  {kCmdDial, false, 2, {19, 75}},
    {kCmdGauge, false, 2, {7, 63}},        {kCmdClock, false, 4, {19, 75, 123, 162}},
    {kCmdNumber, false, 3, {75, 115, 224}}, {kCmdGradient, false, 4, {44, 94, 123, 175}},
    {kCmdSpinner, false, 2, {7, 60}},      {kCmdMemwrite, false, 3, {15, 41, 82}},
    {kCmdText, false, 2, {75, 115}},       {kCmdButton, false, 3, {77, 127, 175}},
    {kCmdToggle, false, 3, {18, 75, 326}}, {kCmdKeys, false, 3, {93, 143, 191}},
    {kCmdSketch, false, 4, {29, 77, 123, 154}}, {kCmdCsketch, false, 4, {17, 65, 111, 142}},
    {kCmdSnapshot, false, 1, {15}},        {kCmdSnapshot2, false, 4, {20, 56, 84, 133}},
    {kCmdInflate, false, 1, {15}},          {kCmdLoadimage, false, 2, {15, 51}},
    {kCmdMediafifo, false, 2, {15, 45}},
    {kCmdVideoframe, false, 1, {15}},
};
constexpr uint64_t kResumeFirstParameter = 15; // the commands that read inputs, then write
constexpr uint64_t kResumeSecondParameter = 41;
constexpr uint64_t kResumeResultLeft = 69;     // a result: what is left after its word comes

// CMD_TOUCH_TRANSFORM reads its twelve inputs (copying them to its RAM), solves, then
// waits for the result's word: the clocks gone when input `n` is missing
constexpr uint32_t kTouchTransformInputs = 12;
constexpr uint64_t kTouchTransformGone[kTouchTransformInputs] = {18, 44, 71, 97, 124, 150, 216, 242, 269, 295, 322, 348};

uint64_t FirmwareResumeGone(uint32_t command, uint32_t paramsRead)
{
    if (command == kCmdTouchTransform)
        return paramsRead < kTouchTransformInputs ? kTouchTransformGone[paramsRead] : 0;
    if (command == kCmdRegread || command == kCmdMemcrc)
    {
        const uint32_t inputs = command == kCmdRegread ? 1 : 2;
        return paramsRead >= inputs ? 0 : paramsRead == 0 ? kResumeFirstParameter : kResumeSecondParameter;
    }
    for (const ResumeSplit& split : kResumeSplits)
    {
        if (split.command != command || paramsRead >= split.count)
            continue;
        if (!split.left)
            return split.clocks[paramsRead];
        // A result's slot: what is left after it of a cost known at the start
        const uint64_t cost = kStart.clocks[command & (kCommandCodes - 1)];
        return cost != kUnmeasured && cost > split.clocks[paramsRead] ? cost - split.clocks[paramsRead] : 0;
    }
    return 0;
}

uint64_t FirmwareResumeClocks(uint32_t command, uint32_t paramsRead, uint64_t clocks, bool& known)
{
    known = true;
    if (command == kCmdTouchTransform)
    {
        if (paramsRead >= kTouchTransformInputs)
            return kResumeResultLeft;
        const uint64_t gone = kTouchTransformGone[paramsRead];
        return clocks > gone ? clocks - gone : 0;
    }
    // REGREAD (address; result) and MEMCRC (address, size; result)
    if (command == kCmdRegread || command == kCmdMemcrc)
    {
        const uint32_t inputs = command == kCmdRegread ? 1 : 2;
        if (paramsRead >= inputs)
            return kResumeResultLeft;
        const uint64_t gone = paramsRead == 0 ? kResumeFirstParameter : kResumeSecondParameter;
        return clocks > gone ? clocks - gone : 0;
    }
    for (const ResumeSplit& split : kResumeSplits)
    {
        if (split.command != command || paramsRead >= split.count)
            continue;
        const uint64_t v = split.clocks[paramsRead];
        if (split.left)
            return v;
        return clocks > v ? clocks - v : 0;
    }
    known = false;
    return clocks;
}

// A wait inside the string of TEXT, BUTTON, TOGGLE or KEYS: the firmware has drawn what
// comes before the label when it reads the string, a word at a time.
struct StringResume
{
    uint32_t command;
    uint32_t headerWords;  // the parameters before the string
    uint32_t optionsWord;  // the parameter with the options
    uint32_t optionsShift; // their place in it
    uint64_t gone, flatGone;
};
constexpr StringResume kStringResumes[] = {
    {kCmdText, 2, 1, 16, 231, 231},
    {kCmdButton, 3, 2, 16, 2060, 721},
    {kCmdToggle, 3, 2, 0, 1150, 833},
    {kCmdKeys, 3, 2, 16, 871, 287},
};
constexpr uint64_t kStringResumeWord = 95;

bool StringResumeGone(uint32_t command, const uint32_t* params, uint32_t paramsRead, uint64_t& gone)
{
    for (const StringResume& r : kStringResumes)
    {
        if (r.command != command || paramsRead < r.headerWords)
            continue;
        const bool flat = (params[r.optionsWord] >> r.optionsShift) & kOptionFlat;
        gone = (flat ? r.flatGone : r.gone) + kStringResumeWord * (paramsRead - r.headerWords);
        return true;
    }
    return false;
}

// The firmware steps its string pointer with a test for the end of RAM_CMD: going across
// it takes kWrapStep more (TEXT, BUTTON, TOGGLE: on each pass over the string); KEYS adds
// its offset to the string's start for each key (kWrapAdd more when the sum wraps, a few
// times per key).
constexpr uint64_t kWrapStep = 4;
constexpr uint32_t kTextAlignedPasses = 2, kTextPasses = 1;   // measured first when centered or right
constexpr uint32_t kButtonPasses = 4, kButtonFlatPasses = 2;  // centered; 3D: twice (shadow)
constexpr uint32_t kToggleLabelPasses = 2;                    // per label (one label: both)
constexpr uint8_t kToggleSeparator = 0xFF;
constexpr uint64_t kKeysWrapPerKey = 12, kKeysFlatWrapPerKey = 6;

uint64_t FirmwareStringWrapClocks(uint32_t command, const uint32_t* params, const uint8_t* text, uint32_t length,
                                  uint32_t beforeEnd)
{
    // The step that crosses: before byte `beforeEnd`, the terminator's included
    if (beforeEnd == 0 || beforeEnd > length)
        return 0;
    switch (command)
    {
    case kCmdText:
    {
        const uint32_t options = params[1] >> 16;
        return kWrapStep * ((options & (kOptionCenterX | kOptionRightX)) ? kTextAlignedPasses : kTextPasses);
    }
    case kCmdButton:
        return kWrapStep * (((params[2] >> 16) & kOptionFlat) ? kButtonFlatPasses : kButtonPasses);
    case kCmdToggle:
    {
        // The off label up to the separator, the on label after it; the step past the
        // separator is taken once (finding the on label)
        uint32_t separator = length;
        for (uint32_t i = 0; i < length; ++i)
            if (text[i] == kToggleSeparator)
            {
                separator = i;
                break;
            }
        if (separator == length)
            return kWrapStep * 2 * kToggleLabelPasses;
        return kWrapStep * (beforeEnd == separator + 1 ? 1 : kToggleLabelPasses);
    }
    case kCmdKeys:
        return (((params[2] >> 16) & kOptionFlat) ? kKeysFlatWrapPerKey : kKeysWrapPerKey) * (length - beforeEnd);
    default:
        return 0;
    }
}

namespace
{

// `clocks` from now, but not before the command would have ended had it not waited
uint64_t NotBeforeItsTime(const EveChip& chip, uint64_t charge, int64_t clocks)
{
    const int64_t unwaited = static_cast<int64_t>(chip.waitStart + charge - chip.state.totalClocks);
    const int64_t at = std::max(clocks, unwaited);
    return at > 0 ? static_cast<uint64_t>(at) : 0;
}

// The clocks left from now of a command that waited for a parameter, `left` of its `charge`
// after the parameter's read: the firmware sees the word at its wait loop's next look (at
// once if it came before the loop began)
uint64_t WaitLoopResume(const EveChip& chip, uint32_t command, uint64_t charge, uint64_t left)
{
    const uint64_t gone = charge > left ? charge - left : 0;
    const uint64_t early = FirmwareWaitLoopEarly(command, chip.state.timing.stall - 1u);
    const uint64_t loop = chip.waitLoopKnown ? chip.waitLoopSince
                                             : chip.waitStart + gone + static_cast<uint64_t>(kWaitLoopAfterWork) - early;
    const uint64_t hook = FirmwareWaitLoopHook(chip, command);
    const int64_t clocks = static_cast<int64_t>(left) - kWaitLoopAfterWork +
                           FirmwareWakeClocks(static_cast<int64_t>(chip.state.totalClocks - loop), hook, hook, hook);
    return NotBeforeItsTime(chip, charge, clocks);
}

uint64_t ResumeLeft(EveChip& chip, uint32_t command, uint64_t charge, bool& known, uint8_t mark)
{
    if (mark == kResumeGone)
        return charge > chip.resumeClocks ? charge - chip.resumeClocks : 0;
    if (mark == kResumeLeft)
        return std::min(charge, chip.resumeClocks);
    const uint32_t paramsRead = chip.state.timing.stall - 1u;
    if (command == kCmdSetrotate)
    {
        // It has turned the old orientation back (more to do for a portrait one) before it
        // reads the new one
        const uint64_t before = kSetrotateUndone + ((RegGet(chip, Reg::Rotate) & kPortraitBit) ? kSetrotatePortraitUndone : 0);
        return charge > before ? charge - before : 0;
    }
    if (command == kCmdSnapshot2 && RegGet(chip, Reg::Pclk) != 0)
    {
        // The scan's wait comes before its parameters are read
        const uint64_t rest = charge > kSnapshot2ScanWait ? charge - kSnapshot2ScanWait : 0;
        return FirmwareResumeClocks(command, paramsRead, rest, known);
    }
    uint64_t gone = 0;
    if (StringResumeGone(command, chip.state.copro.params, paramsRead, gone))
        return charge > gone ? charge - gone : 0;
    const uint64_t pointer = NegativePointerGone(command, paramsRead, chip.state.copro.params);
    return FirmwareResumeClocks(command, paramsRead, charge > pointer ? charge - pointer : 0, known);
}

} // namespace

uint64_t ResumeCharge(EveChip& chip, uint32_t command, uint64_t charge, bool& known)
{
    const uint8_t mark = chip.resumeMark;
    chip.resumeMark = kResumeNone;
    known = true;
    const uint64_t after = chip.waitLoopAfter;
    chip.waitLoopAfter = 0;
    if (after != 0)
    {
        // Seen at the wait loop's next look (at once if it came before the loop); its list
        // stores before the wait are in `after`
        uint32_t words = 0;
        charge += FirmwareStoresBeforeWait(chip, command, chip.state.timing.stall - 1u, chip.state.copro.params, words);
        chip.storesPaid = words;
        const uint64_t hook = FirmwareWaitLoopHook(chip, command);
        const int64_t clocks = static_cast<int64_t>(charge > after ? charge - after : 0) +
                               FirmwareWakeClocks(static_cast<int64_t>(chip.state.totalClocks - chip.waitLoopSince), hook, hook, hook);
        return NotBeforeItsTime(chip, charge, clocks);
    }
    if (command == kCmdMemwrite && chip.state.timing.stall == kMemwriteDataWait)
    {
        // Seen at the wait loop's next look; not before its usual time
        const int64_t waited = static_cast<int64_t>(chip.state.totalClocks - chip.waitLoopSince);
        const uint64_t hook = FirmwarePollClocksAsIs(chip);
        const int64_t left = static_cast<int64_t>(kMemwriteLookToPublish) +
                             FirmwareWakeClocks(waited - MemwriteWaitLoop(charge), hook, hook, hook);
        return left > 0 ? static_cast<uint64_t>(left) : 0;
    }
    // List stores before the wait at 0x1000 and up: their longer path taken then (the
    // command's charge with them, its first words' stores not charged again: WriteDlWord)
    uint32_t words = 0;
    const uint64_t stores = chip.state.timing.stall != 0
                                ? FirmwareStoresBeforeWait(chip, command, chip.state.timing.stall - 1u,
                                                           chip.state.copro.params, words)
                                : 0;
    chip.storesPaid = words;
    const uint64_t left = ResumeLeft(chip, command, charge, known, mark);
    return chip.waitParameter ? WaitLoopResume(chip, command, charge + stores, left) : left;
}

uint64_t FirmwarePollClocksAsIs(const EveChip& chip)
{
    const uint32_t kind = chip.state.animation.kind;
    const bool sketch = kind == kAnimationSketch || kind == kAnimationSketchLine;
    uint64_t clocks = TrackerPollClocks(chip) +
                      (sketch ? chip.sketchHookClocks : AnimationHookClocks(chip));
    if (chip.state.timer.armed)
        clocks += kDlstartTimerArmed + (TimerClocksLeft(chip) == 0 ? kDlstartTimerDue : 0);
    return clocks;
}

uint64_t FirmwarePollClocks(EveChip& chip)
{
    uint64_t clocks = TrackerPoll(chip) + AnimationPollClocks(chip);
    if (chip.state.timer.armed)
        clocks += kDlstartTimerArmed + (TimerClocksLeft(chip) == 0 ? kDlstartTimerDue : 0);
    return clocks;
}

// CMD_DLSTART's swap wait: a round of its loop is the hook poll and kSwapLoopRound clocks; a
// round's look at REG_DLSWAP is kSwapLookToPublish clocks before the publication that follows
// when it sees the swap done (the first round's: as with no wait)
constexpr uint64_t kSwapLoopRound = 29, kSwapLookToPublish = 20;
constexpr uint64_t kSwapWakeLag = 1; // the coprocessor goes on in the clock the swap is done

// CMD_SWAP writes REG_DLSWAP this many clocks before it publishes
constexpr uint64_t kSwapWriteBeforePublish = 8;

void FirmwareSwapRequested(EveChip& chip)
{
    // (its own clocks are still in the step's charge)
    const uint64_t publish = chip.state.totalClocks + chip.state.timing.charged + chip.charge;
    chip.swapRequestClock = publish > kSwapWriteBeforePublish ? publish - kSwapWriteBeforePublish : 0;
    // The request waits for the scan (a swap done at once was told by RequestSwap): told at that clock
    if (chip.swapToldLater && chip.state.scan.dlswapPending != 0)
        TellSwap(chip, EVE_SWAP_REQUESTED, chip.state.scan.dlswapPending, false, false, chip.swapRequestClock);
}

void FirmwareSwapWaitBegins(EveChip& chip)
{
    chip.swapWaitPublish = chip.state.totalClocks + chip.state.timing.charged;
}

void FirmwareSwapWaitEnds(EveChip& chip)
{
    const uint64_t now = chip.state.totalClocks;
    const uint64_t firstLook = chip.swapWaitPublish - kSwapLookToPublish;
    const uint64_t round = kSwapLoopRound + FirmwarePollClocksAsIs(chip);
    const uint64_t rounds = now > firstLook ? (now - firstLook + round - 1) / round : 0;
    const uint64_t publish = chip.swapWaitPublish + rounds * round;
    chip.state.timing.charged = publish > now ? publish - now + kSwapWakeLag : 0;
}

// The firmware's clocks from a command's start to its fault at its first list word's store:
// what it does before that word (the widgets' common start, a spinner's first frame, a
// calibration's screen) and the fault's own clocks. A matrix's or a font's words come first.
constexpr uint64_t kListFaultWidget = 83;     // text, button, number, bars, gradient
constexpr uint64_t kListFaultKeys = 68;
constexpr uint64_t kListFaultToggle = 181;
constexpr uint64_t kListFaultDial = 190;
constexpr uint64_t kListFaultGauge = 186;
constexpr uint64_t kListFaultClock = 268;
constexpr uint64_t kListFaultSpinner = 850;   // styles 0...2: their first frame's points first
constexpr uint64_t kListFaultSpinnerDots = 185; // style 3
constexpr uint32_t kSpinnerDotsStyle = 3;
constexpr uint64_t kListFaultSetbitmap = 113;
constexpr uint64_t kListFaultSetmatrix = 117;
constexpr uint64_t kListFaultFont = 112;      // CMD_SETFONT2, CMD_ROMFONT
constexpr uint64_t kListFaultCalibrate = 89;

// The words read before that store: the widgets store their first word before they read
// their parameters; a dial, gauge, toggle or spinner reads its position first, a clock its
// size and options too, a bitmap or font command its handle or address
constexpr uint32_t kListFaultCodeOnly = 1;
constexpr uint32_t kListFaultFirstParameter = 2;
constexpr uint32_t kListFaultTwoParameters = 3;
constexpr uint32_t kListFaultFourParameters = 5;

uint32_t FirmwareListFaultWords(uint32_t command)
{
    switch (command)
    {
    case kCmdText:
    case kCmdButton:
    case kCmdNumber:
    case kCmdProgress:
    case kCmdSlider:
    case kCmdScrollbar:
    case kCmdGradient:
    case kCmdKeys:
    case kCmdSetmatrix:
    case kCmdCalibrate: return kListFaultCodeOnly;
    case kCmdSetbitmap:
    case kCmdSetfont2:
    case kCmdRomfont: return kListFaultFirstParameter;
    case kCmdToggle:
    case kCmdDial:
    case kCmdGauge:
    case kCmdSpinner: return kListFaultTwoParameters;
    case kCmdClock: return kListFaultFourParameters;
    default: return 0;
    }
}

uint64_t FirmwareListFaultClocks(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdText:
    case kCmdButton:
    case kCmdNumber:
    case kCmdProgress:
    case kCmdSlider:
    case kCmdScrollbar:
    case kCmdGradient: return kListFaultWidget;
    case kCmdKeys: return kListFaultKeys;
    case kCmdToggle: return kListFaultToggle;
    case kCmdDial: return kListFaultDial;
    case kCmdGauge: return kListFaultGauge;
    case kCmdClock: return kListFaultClock;
    case kCmdSpinner:
        return (c.params[1] & (kSpinnerStyles - 1)) == kSpinnerDotsStyle ? kListFaultSpinnerDots : kListFaultSpinner;
    case kCmdSetbitmap: return kListFaultSetbitmap;
    case kCmdSetmatrix: return kListFaultSetmatrix;
    case kCmdSetfont2:
    case kCmdRomfont: return kListFaultFont;
    case kCmdCalibrate: return kListFaultCalibrate;
    default: return 0;
    }
}

uint32_t MemoryCommandSize(uint32_t command, const uint32_t* params)
{
    switch (command)
    {
    case kCmdMemset:
    case kCmdMemcpy:
        return params[2];
    case kCmdMemzero:
    case kCmdAppend:
    case kCmdMemcrc:
        return params[1];
    default:
        return 0;
    }
}

bool HugeMemoryCommand(uint32_t command, const uint32_t* params)
{
    return MemoryCommandSize(command, params) > kHugeMemoryBytes;
}

uint64_t HugeMemoryClocks(const EveChip& chip, uint64_t count, bool begun)
{
    const CoproState& c = chip.state.copro;
    const uint32_t* p = c.params;
    const uint32_t total = MemoryCommandSize(c.command, p);
    const uint32_t n = static_cast<uint32_t>(count);
    switch (c.command)
    {
    case kCmdMemset:
        return FillClocks(kMemsetBase, p[0], n);
    case kCmdMemzero:
        return FillClocks(kMemzeroBase, p[0], n);
    case kCmdMemcpy:
        return CopyClocksAs(kMemcpyBase, p[0], p[1], total, count);
    case kCmdAppend:
        return CopyClocksAs(kAppendBase, begun ? p[kAppendListStart] : RegGet(chip, Reg::CmdDl), p[0], total, count);
    case kCmdMemcrc:
        return CrcClocks(p[0], n);
    default:
        return 0;
    }
}

// Pieces end at multiples of kHugeStepBytes (whole words): there the formulas' bytes before and after the words are
// the same at every piece's end, so each piece's clocks are positive and together they are the whole command's
uint32_t HugeStepUnits(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint64_t done = c.done;
    const uint64_t next = (done / kHugeStepBytes + 1) * kHugeStepBytes;
    return static_cast<uint32_t>(std::min<uint64_t>(next, c.total) - done);
}

uint64_t FirmwareStartClocks(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint32_t* p = c.params;
    if (HugeMemoryCommand(c.command, p))
        return HugeMemoryClocks(chip, 0, false); // its pieces take the rest as they run (MemPlan)
    switch (c.command)
    {
    case kCmdDlstart:
    {
        // Its hook poll looks at REG_CLOCK some clocks into it: the timer as it finds it then
        const bool dueNow = chip.state.timer.armed && TimerClocksLeft(chip) == 0;
        // (from now: what is still charged before it, less a wake's credit)
        const uint64_t read = chip.state.timing.charged + kDlstartReadsClock - std::min(chip.wakeCredit, kDlstartReadsClock);
        const bool seen = chip.state.timer.armed && TimerClocksLeft(chip) <= read;
        const uint64_t clocks = kDlstart + FirmwarePollClocks(chip) - (dueNow ? kDlstartTimerDue : 0) + (seen ? kDlstartTimerDue : 0);
        if (seen)
            CoproFireTimer(chip);
        return clocks;
    }
    case kCmdInterrupt:
        return p[0] == 0 ? kInterruptNow
                         : kInterruptArm + FirmwareMulDivRun(static_cast<int32_t>(p[0]),
                                                             static_cast<int32_t>(RegGet(chip, Reg::Frequency)),
                                                             static_cast<int32_t>(kMillisecondsPerSecond))
                                               .clocks;
    case kCmdScale:
        return kScale + FirmwareMulDivRun(kFixedOneValue, kFixedOneValue, static_cast<int32_t>(p[0])).clocks +
               FirmwareMulDivRun(kFixedOneValue, kFixedOneValue, static_cast<int32_t>(p[1])).clocks;
    case kCmdRotate:
        return RotateClocks(p[0]);
    case kCmdSpinner:
    {
        const uint32_t style = p[1] & (kSpinnerStyles - 1);
        return kSpinnerCommand[style] + kSpinnerHook[style] + SpinnerFrameClocks(style, RegGet(chip, Reg::Frames)) +
               SpinnerListClocks(chip, style) + SpinnerLengthClocks(chip, kSpinnerFramePercent[style]);
    }
    case kCmdScreensaver:
        return kScreensaverCommand + ScreensaverHookClocks(chip);
    case kCmdSnapshot:
        return kSnapshot;
    case kCmdSnapshot2:
        return kSnapshot2 + (RegGet(chip, Reg::Pclk) != 0 ? kSnapshot2ScanWait + kSnapshot2ScanRestore : 0);
    case kCmdSketch:
        return (RegGet(chip, Reg::TouchConfig) & kTouchConfigResistive) ? kSketchPointsCommand : kSketchLineCommand;
    case kCmdCsketch:
        return kCsketchCommand;
    case kCmdInflate:
        return InflateClockModel::StartClocks() + NegativePointerClocks(p[0]);
    case kCmdLoadimage:
        // To the magic's data check
        return PngClockModel::StartClocks((p[1] & kOptionMediafifo) != 0) + NegativePointerClocks(p[0]);
    case kCmdPlayvideo:
    case kCmdVideostart:
    case kCmdVideoframe:
        return VideoStartClocks(chip);
    case kCmdTrack:
    {
        const bool ready = !TrackIsFirst(chip);
        // The first one clears the tracker table before it reads its parameters: its wait for
        // them already polls the trackers, which eve-emu's does not count yet
        for (uint32_t i = 0; i < kTrackParameters; ++i)
            ResumeMark(chip, i, kResumeLeft, kTrackResumeLeft[i] + (ready ? 0 : TrackerFirstPollClocks(chip)));
        return ready ? kTrack : kTrackFirst;
    }
    case kCmdSetrotate:
        return kSetrotateClocks[RegGet(chip, Reg::Rotate) % kRotations][p[0] % kRotations];
    case kCmdSetbitmap:
        return SetbitmapClocks(p[1]);
    case kCmdMemset:
        return FillClocks(kMemsetBase, p[0], p[2]);
    case kCmdMemzero:
        return FillClocks(kMemzeroBase, p[0], p[1]);
    case kCmdMemcpy:
        return CopyClocks(kMemcpyBase, p[0], p[1], p[2]);
    case kCmdAppend:
        return CopyClocks(kAppendBase, RegGet(chip, Reg::CmdDl), p[0], p[1]);
    case kCmdMemcrc:
        return CrcClocks(p[0], p[1]);
    case kCmdMemwrite:
        return p[1] != 0 ? 0 : kMemwriteEmpty + (MemwriteByteMode(c) ? 1 : 0); // else the data words charge
    default:
        return kStart.clocks[c.command & (kCommandCodes - 1)];
    }
}

void ChargeMemwriteWord(EveChip& chip, uint32_t wordIndex, bool last)
{
    const CoproState& c = chip.state.copro;
    const bool byteMode = MemwriteByteMode(c);
    Charge(chip, MemwriteWordClocks(c, wordIndex == 0));
    if (!last)
        return;
    const uint32_t lastBytes = c.params[1] - kRingWordBytes * wordIndex;
    ChargeAfter(chip, byteMode ? kMemwriteByteTail + kMemwriteTailByte * lastBytes : kMemwriteWordTail);
    chip.state.timing.tailIsWork = 1;
}

bool FirmwarePublishesEachWord(uint32_t code)
{
    return code == kCmdMemwrite || code == kCmdInflate || code == kCmdLoadimage ||
           code == kCmdPlayvideo || code == kCmdVideostart || code == kCmdVideoframe;
}

} // namespace EveLib

extern "C" void EveSetCoprocessorTiming(EveChip* chip, EveCoprocessorTiming timing)
{
    EveLib::CoproSetFirmwareTiming(*chip, timing == EVE_COPRO_TIMING_FIRMWARE);
}
