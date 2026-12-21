// eve-emu - CMD_LOGO: the animation the FT81x firmware plays, frame by frame as it draws it.
//
// The command inflates its pictures from ROM to RAM_G 0, writes a shading mask for the balls
// after them, then shows 128 display lists, each written after the swap of the one before it.
// At the end REG_CMD_READ and REG_CMD_WRITE are both 0, whatever the ring holds.
// Positions are thousandths of the screen's width (kUnit), in 1/16 pixel for the vertices.
#include "eve-copro.h"

#include <algorithm>

namespace EveLib
{

namespace
{

// Display list words [PG §4].
constexpr uint32_t kOpcodeShiftDl = 24;
constexpr uint32_t kOpDisplay = 0x00, kOpBitmapSource = 0x01, kOpClearColorRgb = 0x02, kOpColorRgb = 0x04,
                   kOpBitmapHandle = 0x05, kOpBitmapLayout = 0x07, kOpBitmapSize = 0x08, kOpBlendFunc = 0x0B,
                   kOpPointSize = 0x0D, kOpLineWidth = 0x0E, kOpColorA = 0x10, kOpBegin = 0x1F, kOpColorMask = 0x20,
                   kOpSaveContext = 0x22, kOpRestoreContext = 0x23, kOpClear = 0x26, kOpBitmapLayoutH = 0x28,
                   kOpBitmapSizeH = 0x29;
constexpr uint32_t kBeginBitmaps = 1, kBeginPoints = 2, kBeginLines = 3;
constexpr uint32_t kMaskAlpha = 0x1, kMaskRgb = 0xE;
constexpr uint32_t kBlendDstAlphaZero = 0x18, kBlendOneZero = 0x08, kBlendDstAlphaOneMinusDstAlpha = 0x1D;
constexpr uint32_t kClearAll = 7;
constexpr uint32_t kPointSizeMask = 0x1FFF, kLineWidthMask = 0xFFF, kAlphaMask = 0xFF, kSourceMask = 0x3FFFFF;
constexpr uint32_t kVertex2fTag = 1u << 30, kVertex2fXShift = 15, kVertex2fMask = 0x7FFF;
constexpr uint32_t kFormatL4 = 2, kFormatL8 = 3, kFormatRgb565 = 7;
constexpr uint32_t kLayoutFormatShift = 19, kLayoutStrideShift = 9, kLayoutHStrideShift = 2;
constexpr uint32_t kLayoutFormatMask = 0x1F, kLayoutStrideMask = 0x3FF, kSizeMask = 0x1FF, kHighBitsMask = 3;
constexpr uint32_t kSizeBits = 9, kStrideBits = 10;
constexpr uint32_t kSizeFilterShift = 20, kSizeWrapXShift = 19, kSizeWrapYShift = 18, kSizeHWidthShift = 2;
constexpr uint32_t kRotateSwapsSides = 2;
constexpr uint32_t kDlswapFrame = 2;

// The pictures: a zlib stream in ROM, inflated to RAM_G 0: the balls' picture (RGB565), then
// the text (L4). The balls' mask (L8, one row repeated) goes after them.
constexpr uint32_t kPicturesInRom = 0x200750, kRomEnd = 0x300000;
constexpr uint32_t kPicture = 0, kPictureStride = 64, kPictureHeight = 32, kPictureHandle = 0;
constexpr uint32_t kTextSource = 0x800, kTextStride = 95, kTextHeight = 175, kTextHandle = 1, kTextSize = 2048;
constexpr uint32_t kMaskSource = 0x7000, kMaskHandle = 2;
constexpr int32_t kMaskLevel = 150;
constexpr uint32_t kSubpixelShift = 4;

constexpr uint32_t kFixedShift = 16;
constexpr uint32_t kUnitShift = 9; // positions are n x width x 512 / 65536
constexpr uint32_t kHeightToMiddleShift = 3; // the middle of the height in 1/16 pixel

// The scene, in kUnit units of the width
constexpr int32_t kBallRadius = 357, kBallSide = 47; // the side in whole pixels
constexpr int32_t kBallStart = -400, kBallEnd = 831;
constexpr int32_t kBallLeftSpots[] = {351, 564}; // the balls left behind once the first one passes
constexpr int32_t kBallPictureOffset = -360, kBallHighlightOffset = -60;
constexpr int32_t kShadowOffset = 24; // 1/16 pixel
constexpr int32_t kTextStart = -100, kTextEnd = 1265;
constexpr int32_t kLines = 11, kThickLine = 21, kThinLine = 6;
constexpr uint32_t kWhite = 0xFFFFFF, kShadowColor = 0x646464, kBallColor = 0xE22E10, kTextColor = 0;

// Scales: 16.16 for a screen 480 wide
constexpr int32_t kScaleWidth = 480;
constexpr int32_t kPictureScale = 0x86E9, kTextScale = 0xE8F5, kTextScaleStart = 0x60000;
constexpr int32_t kTextDown = 50, kPercent = 100;  // the text's place, % of the height
constexpr int32_t kTextUp = -87 * kFixedOne;       // the text's middle

constexpr int32_t kTimeStep = 0x200; // of 1.0: 128 frames
constexpr uint32_t kFrames = static_cast<uint32_t>(kFixedOne / kTimeStep);

enum Stage : uint8_t
{
    kStageDraw,  // the next frame's list
    kStageSwap,  // its REG_DLSWAP write, once the drawing's clocks passed
    kStageShown, // waiting for the swap
    kStageHang,  // a screen too narrow for the mask's loop: the firmware never ends it
};

uint32_t Dl(uint32_t opcode, uint32_t fields)
{
    return (opcode << kOpcodeShiftDl) | fields;
}

uint32_t Vertex(int32_t x, int32_t y)
{
    return kVertex2fTag | ((static_cast<uint32_t>(x) & kVertex2fMask) << kVertex2fXShift) |
           (static_cast<uint32_t>(y) & kVertex2fMask);
}

int32_t FixedMul(int32_t a, int32_t b)
{
    return static_cast<int32_t>((static_cast<int64_t>(a) * b) >> kFixedShift);
}

int32_t Clamp01(int32_t t)
{
    return std::min(std::max(t, 0), kFixedOne);
}

int32_t Smooth(int32_t t) // t t (3 - 2 t)
{
    return FixedMul(3 * kFixedOne - 2 * t, FixedMul(t, t));
}

int32_t Lerp(int32_t from, int32_t to, int32_t t)
{
    return FixedMul(to, t) + FixedMul(from, kFixedOne - t);
}

// A frame's list, or the preparation, with the firmware's clocks of what depends on the
// parameters.
class Scene
{
public:
    explicit Scene(EveChip& chip) : chip_(chip), swapped_((RegGet(chip, Reg::Rotate) & kRotateSwapsSides) != 0) {}

    uint32_t MaskSize() { return static_cast<uint32_t>(2 * Unit(kBallRadius)) >> kSubpixelShift; }
    void Mask(uint32_t size);
    void Frame(int32_t time);
    uint64_t clocks() const { return clocks_; }

private:
    int32_t Side(Reg normal, Reg swapped)
    {
        clocks_ += swapped_ ? FirmwareClocks::kSwappedSide : 0;
        return static_cast<int32_t>(RegGet(chip_, swapped_ ? swapped : normal));
    }
    int32_t Width() { return Side(Reg::Hsize, Reg::Vsize); }
    int32_t Height() { return Side(Reg::Vsize, Reg::Hsize); }
    int32_t Middle() { return static_cast<int32_t>(static_cast<uint32_t>(Height()) << kHeightToMiddleShift); }
    int32_t Unit(int32_t n) { return FixedMul(n * (1 << kUnitShift), Width()); }
    int32_t MulDiv(int32_t a, int32_t b, int32_t c)
    {
        const FirmwareMulDiv r = FirmwareMulDivRun(a, b, c);
        clocks_ += r.clocks;
        return r.value;
    }
    Scene& operator<<(uint32_t word)
    {
        WriteDlWord(chip_, word);
        return *this;
    }
    Scene& Handle(uint32_t handle, uint32_t source)
    {
        return *this << Dl(kOpBitmapHandle, handle) << Dl(kOpBitmapSource, source & kSourceMask);
    }
    Scene& Layout(uint32_t format, uint32_t stride, uint32_t height)
    {
        return *this << Dl(kOpBitmapLayoutH, (((stride >> kStrideBits) & kHighBitsMask) << kLayoutHStrideShift) |
                                                 ((height >> kSizeBits) & kHighBitsMask))
                     << Dl(kOpBitmapLayout, ((format & kLayoutFormatMask) << kLayoutFormatShift) |
                                                ((stride & kLayoutStrideMask) << kLayoutStrideShift) | (height & kSizeMask));
    }
    Scene& Size(uint32_t filter, uint32_t wrapX, uint32_t wrapY, uint32_t width, uint32_t height)
    {
        return *this << Dl(kOpBitmapSizeH, (((width >> kSizeBits) & kHighBitsMask) << kSizeHWidthShift) |
                                               ((height >> kSizeBits) & kHighBitsMask))
                     << Dl(kOpBitmapSize, (filter << kSizeFilterShift) | (wrapX << kSizeWrapXShift) |
                                              (wrapY << kSizeWrapYShift) | ((width & kSizeMask) << kSizeBits) |
                                              (height & kSizeMask));
    }
    Scene& Target(uint32_t mask, uint32_t blend) { return *this << Dl(kOpColorMask, mask) << Dl(kOpBlendFunc, blend); }
    void Matrix(int32_t* m)
    {
        for (uint32_t i = kMatrixSize; i-- > 0;)
            *this << TransformWord(i, m[i]);
    }
    // CMD_SCALE's part of the matrix: the firmware divides once per axis
    void Scale(int32_t* m, int32_t scale)
    {
        MulDiv(kFixedOne, kFixedOne, scale);
        MulDiv(kFixedOne, kFixedOne, scale);
        MatrixScale(m, scale, scale);
    }
    void Bitmaps();
    void LeftBall(int32_t spot, int32_t ball);
    void Lines();
    void Ball(int32_t x);
    void Text(int32_t time);

    EveChip& chip_;
    bool swapped_;
    uint64_t clocks_ = 0;
};

// The mask's row: 0 at the left edge rising smoothly to kMaskLevel in the middle and on.
void Scene::Mask(uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
    {
        const int32_t t = Clamp01(MulDiv(static_cast<int32_t>(i), kFixedOne, static_cast<int32_t>(size >> 1)));
        BusWrite(chip_, kMaskSource + i, static_cast<uint8_t>(FixedMul(kMaskLevel, Smooth(t))));
    }
}

void Scene::Bitmaps()
{
    const uint32_t mask = chip_.state.copro.total; // as the command found the screen
    Handle(kTextHandle, kTextSource).Layout(kFormatL4, kTextStride, kTextHeight).Size(1, 0, 0, kTextSize, kTextSize);
    Handle(kMaskHandle, kMaskSource).Layout(kFormatL8, mask, 1);
    uint32_t side = static_cast<uint32_t>(Unit(kBallSide));
    Size(0, 0, 1, side, side);
    Handle(kPictureHandle, kPicture).Layout(kFormatRgb565, kPictureStride, kPictureHeight);
    side = static_cast<uint32_t>(Unit(kBallSide));
    Size(0, 1, 1, side, side);
}

// A ball the first one left at `spot`, once it is past it.
void Scene::LeftBall(int32_t spot, int32_t ball)
{
    const int32_t x = Unit(spot);
    if (ball < x)
        return;
    const int32_t y = Middle();
    *this << Dl(kOpSaveContext, 0) << Dl(kOpBegin, kBeginPoints) << Dl(kOpColorRgb, kWhite) << Vertex(x, y);
    Target(kMaskAlpha, kBlendOneZero) << Vertex(x, y);
    const int32_t offset = Unit(kBallPictureOffset);
    Target(kMaskAlpha, kBlendDstAlphaZero) << Dl(kOpBegin, kBeginBitmaps) << Dl(kOpBitmapHandle, kMaskHandle)
                                           << Vertex(x + offset, y + offset) << Dl(kOpBegin, kBeginPoints)
                                           << Dl(kOpColorRgb, kBallColor);
    Target(kMaskRgb, kBlendDstAlphaOneMinusDstAlpha) << Vertex(x, y) << Dl(kOpRestoreContext, 0);
    clocks_ += FirmwareClocks::kLogoLeftBall;
}

// The lines across the balls: erased there, the first and the last thicker.
void Scene::Lines()
{
    *this << Dl(kOpColorRgb, kWhite) << Dl(kOpBegin, kBeginLines);
    for (int32_t i = 0; i < kLines; ++i)
    {
        const bool thin = i > 0 && i < kLines - 1;
        *this << Dl(kOpLineWidth, static_cast<uint32_t>(Unit(thin ? kThinLine : kThickLine)) & kLineWidthMask);
        const int32_t radius = Unit(kBallRadius), middle = Middle();
        const int32_t y = Lerp(middle + radius, middle - radius, MulDiv(i, kFixedOne, kLines - 1));
        *this << Vertex(0, y) << Vertex(Unit(kBallEnd), y);
    }
    Target(kMaskAlpha, kBlendDstAlphaZero) << Dl(kOpClear, kClearAll) << Dl(kOpRestoreContext, 0);
}

void Scene::Ball(int32_t x)
{
    int32_t* m = chip_.state.copro.matrix;
    *this << Dl(kOpSaveContext, 0);
    MatrixLoadIdentity(m);
    Scale(m, MulDiv(kPictureScale, Width(), kScaleWidth));
    Matrix(m);
    const int32_t y = Middle();
    *this << Dl(kOpBegin, kBeginPoints) << Dl(kOpColorMask, kMaskRgb) << Dl(kOpColorRgb, kWhite)
          << Vertex(x + Unit(kBallHighlightOffset), y) << Dl(kOpColorRgb, kShadowColor)
          << Vertex(x + kShadowOffset, y + kShadowOffset);
    Target(kMaskAlpha, kBlendOneZero) << Vertex(x, y);
    const int32_t offset = Unit(kBallPictureOffset);
    Target(kMaskRgb, kBlendDstAlphaOneMinusDstAlpha) << Dl(kOpColorRgb, kWhite) << Dl(kOpBegin, kBeginBitmaps)
                                                     << Vertex(x + offset, y + offset) << Dl(kOpRestoreContext, 0);
}

// The text flies in during the second half: its scale, place and alpha slow down to the end.
void Scene::Text(int32_t time)
{
    const int32_t left = kFixedOne - Clamp01(2 * time - kFixedOne);
    const int32_t square = FixedMul(left, left);
    const int32_t t = kFixedOne - FixedMul(square, square);
    int32_t* m = chip_.state.copro.matrix;
    *this << Dl(kOpBegin, kBeginBitmaps);
    MatrixLoadIdentity(m);
    MatrixTranslate(m, 0, MulDiv(kTextDown * kFixedOne, Height(), kPercent));
    Scale(m, Lerp(kTextScaleStart, MulDiv(kTextScale, Width(), kScaleWidth), t));
    MatrixTranslate(m, 0, kTextUp);
    Matrix(m);
    *this << Dl(kOpColorRgb, kTextColor) << Dl(kOpColorA, static_cast<uint32_t>(FixedMul(kAlphaMask, t)) & kAlphaMask)
          << Dl(kOpBitmapHandle, kTextHandle);
    const int32_t from = Unit(kTextStart);
    *this << Vertex(Lerp(from, Unit(kTextEnd), t), 0);
}

void Scene::Frame(int32_t time)
{
    *this << Dl(kOpClearColorRgb, kWhite) << Dl(kOpClear, kClearAll);
    Bitmaps();
    *this << Dl(kOpPointSize, static_cast<uint32_t>(Unit(kBallRadius)) & kPointSizeMask) << Dl(kOpSaveContext, 0);
    const int32_t from = Unit(kBallStart);
    const int32_t ball = Lerp(from, Unit(kBallEnd), Smooth(Smooth(Clamp01(time))));
    for (const int32_t spot : kBallLeftSpots)
        LeftBall(spot, ball);
    Lines();
    Ball(ball);
    Text(time);
    *this << Dl(kOpDisplay, 0);
    clocks_ += FirmwareClocks::kLogoFrame;
}

// The pictures from ROM to RAM_G (nothing without a ROM image). CMD_GETPTR does not see them.
void InflatePictures(EveChip& chip)
{
    void* state = chip.decoderState.get();
    chip.inflate->Begin(state, chip.inflate->user);
    uint32_t read = kPicturesInRom, held = 0, written = 0;
    for (;;)
    {
        uint8_t* input = chip.inputBuffer.get();
        while (held < kWorkBufferSize && read < kRomEnd)
            input[held++] = RomByte(chip, read++);
        size_t inUsed = 0, outWritten = 0;
        const EveDecodeStatus status = chip.inflate->Run(state, chip.inflate->user, input, held, &inUsed,
                                                         chip.workBuffer.get(), kWorkBufferSize, &outWritten);
        if (status == EVE_DECODE_ERROR)
            return;
        for (size_t i = 0; i < outWritten; ++i)
            BusWrite(chip, kPicture + written++, chip.workBuffer[i]);
        if (status == EVE_DECODE_OK || (inUsed == 0 && outWritten == 0))
            return;
        held -= static_cast<uint32_t>(inUsed);
        std::copy(input + inUsed, input + inUsed + held, input);
    }
}

} // namespace

// The fields of the command in flight: stage; done, the frames shown; total, the mask's size;
// crc, the clock of the swap's write (low 32 bits).
bool LogoBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    InflatePictures(chip);
    Scene scene(chip);
    c.total = scene.MaskSize();
    scene.Mask(c.total);
    c.stage = c.total == 0 ? kStageHang : kStageDraw;
    if (chip.firmwareTiming)
        Charge(chip, FirmwareClocks::kLogoPictures + FirmwareClocks::kLogoMaskByte * c.total + scene.clocks());
    return false;
}

StepPlan LogoPlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    CoproTimingState& t = chip.state.timing;
    uint64_t cost = 0;
    switch (c.stage)
    {
    case kStageDraw:
        break;
    case kStageSwap:
        cost = t.charged;
        t.charged = 0;
        break;
    case kStageShown:
        if (RegGet(chip, Reg::Dlswap) != 0)
        {
            c.phase = EVE_COPRO_WAITING_SWAP;
            return NotReady();
        }
        if (chip.firmwareTiming)
        {
            // The firmware looks at REG_DLSWAP in a loop: the first look that finds it 0
            const uint64_t waited = static_cast<uint32_t>(chip.state.totalClocks) - c.crc;
            const uint64_t first = FirmwareClocks::kLogoFirstLook, step = FirmwareClocks::kLogoLook;
            cost = waited <= first ? first - waited : (step - (waited - first) % step) % step;
            if (c.done + 1 == kFrames)
                cost += FirmwareClocks::kLogoEnd;
        }
        break;
    default:
        c.phase = EVE_COPRO_EXECUTING;
        return NotReady();
    }
    return StepPlan{true, 0, cost};
}

void LogoApply(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.stage)
    {
    case kStageDraw:
    {
        RegSet(chip, Reg::CmdDl, 0);
        c.displayListFull = 0;
        Scene scene(chip);
        scene.Frame(static_cast<int32_t>(c.done) * kTimeStep);
        if (chip.firmwareTiming)
            Charge(chip, scene.clocks());
        c.stage = kStageSwap;
        return;
    }
    case kStageSwap:
        c.stage = kStageShown;
        c.crc = static_cast<uint32_t>(chip.state.totalClocks);
        WriteRegister32(chip, Reg::Dlswap, kDlswapFrame);
        return;
    default:
        break;
    }
    c.stage = kStageDraw;
    if (++c.done < kFrames)
        return;
    RegSet(chip, Reg::CmdWrite, 0); // words written meanwhile are dropped
    SetRingRead(chip, 0);
    CompleteCommand(chip);
}

} // namespace EveLib
