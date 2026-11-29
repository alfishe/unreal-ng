#pragma once

#include <atomic>
#include <memory>
#include <mutex>

#include "emulator/video/next/nextlayerframe.h"
#include "emulator/video/next/nextpicturewindow.h"
#include "emulator/video/next/nextvideorenderer.h"
#include "emulator/video/screen.h"

class PortDecoder_Next;
class NextCopper;

/// The ZX Spectrum Next picture (design-video-timing.md): one mode, M_NEXT, one 720 x 576 framebuffer: the 360 x 288 HDMI picture of
/// zxula_timing.vhd doubled, the 320 x 256 grid drawn line by line by NextVideoRenderer (every line twice) inside the outer border
/// (NextPictureWindow::Origin), from the register and memory state of the moment the beam leaves the line. The beam
/// timing - contention, the interrupt, the frame length - is the ZX family of NR #03 (Screen::GetTimingDescriptor), so
/// the 256-line visible window starts 32 lines above the paper.
///
/// A line is drawn in segments: a copper MOVE and a CPU write of the border colour (port #FE) split it where their effect reaches the
/// output (PictureLatencyOf, BorderEffectHalfPixel). Border writes do not cut the drawing: they queue their place and the line is drawn
/// once, its border in runs (a beeper loop writes #FE every few dozen T-states); the layer record keeps a segment per run.
/// The outer border around the grid takes the colour of each line's start and end.
class ScreenNext : public Screen
{
public:
    ScreenNext() = delete;
    explicit ScreenNext(EmulatorContext* context);
    ~ScreenNext() override = default;

    /// region <Screen>
    void CreateTables() override {}
    void DetectRaster() override;
    void InitFrame() override;
    void SetVideoMode(VideoModeEnum mode) override;
    void UpdateScreen() override;
    void DrawRange(uint32_t fromTstate, uint32_t toTstate) override;
    void RenderFrameBatch() override;
    void RenderOnlyMainScreen() override;
    void FillBorderWithColor(uint8_t color) override;
    /// A CPU write of port #FE: the pixels before the new colour reaches the output are drawn with the old one first
    void SetBorderColor(uint8_t color) override;
    /// The layers' memory in the 16K banks (bank B = pieces 4B..4B+3): the ULA (bank 5 or 7, by its Timex mode), LoRes
    /// (bank 5), Layer 2 (NR #12, 3 to 5 banks by NR #70), the tilemap (NR #6E / #6F, bank 5 or the 8K of bank 7).
    /// Sprite patterns and the palettes live in the Next state, not counted
    void DescribeDisplayedMemory(std::vector<ScreenMemorySpan>& out) const override;
    /// The paper, or the whole 320 x 256 grid in Layer 2's 320 x 256 / 640 x 256 modes (no border); the bounding box of the
    /// enabled layers' clip windows (nextpicturewindow.h)
    PictureRect WorkingWindow() const override;
    PictureRect ContentWindow() const override;
    /// endregion

    /// The picture's layer setup as one byte, the video_mode event's code on the Next (its VideoModeEnum is always M_NEXT):
    ///   bits 1-0 the ULA layer: 0 the standard screen (either display file), 1 Timex hi-colour, 2 Timex hi-res (port #FF
    ///            bits 2:0; none on the shadow screen), 3 LoRes (NR #15 bit 7); 0 while the ULA is off
    ///   bit 2    the ULA off (NR #68 bit 7)
    ///   bit 3    the tilemap on (NR #6B bit 7); bit 4 its 80 x 32 mode (NR #6B bit 6), only with bit 3
    ///   bit 5    Layer 2 on (port #123B bit 1 / NR #69 bit 7); bits 7-6 its resolution (NR #70 bits 5:4: 0 256 x 192,
    ///            1 320 x 256, 2 640 x 256), only with bit 5
    /// Scrolls, palettes, clip windows, the layer order and the sprites are not part of it
    static uint8_t ModeCode(uint8_t portFf, bool shadowScreen, bool layer2Enabled, uint8_t nr15, uint8_t nr68, uint8_t nr6B,
                            uint8_t nr70);
    /// The code of the machine's registers now; 0 without a Next port decoder
    uint8_t ModeCode() const;

    /// Copper time (28 MHz clocks from the first paper line) of a T-state of the frame
    uint64_t CopperClock(uint32_t tstate) const;
    /// The beam now as copper time
    uint64_t CopperClockNow() { return CopperClock(GetCurrentTstate()); }

    /// The board's copper takes its clock, its geometry and its picture hook from the raster (the machine owns the copper and runs it;
    /// the picture only follows: before a MOVE writes, the pixels the old state made are drawn)
    void BindCopper(NextCopper& copper);
    /// Draw every pixel before copper time `clock` (a MOVE is about to write at it): the lines before its line, and its line up to its pixel
    void RenderBeforeCopperClock(uint64_t clock, uint8_t reg, uint8_t value);
    /// How a copper MOVE of a register reaches the output (measured on the simulated RTL, tools/poc/028-next-video-pipeline-alignment): `clocks`
    /// 28 MHz clocks from the copper seeing a WAIT true to the first changed pixel; `quantum` the group the register is read for (4: a
    /// pixel, 32: an 8-pixel cell), the effect starting at the next group boundary. 0 clocks: not measured, drawn at the write
    struct PictureLatency
    {
        unsigned clocks;
        unsigned quantum;
    };
    /// For a MOVE of `value` over `previous` in `reg`: the changed bits decide (the earliest of them when they differ). `paletteWriteSelect`
    /// is NR #43 bits 6:4, the palette NR #41 / #44 write to (each palette's lookup is a different stage)
    static PictureLatency PictureLatencyOf(uint8_t reg, uint8_t previous, uint8_t value, uint8_t paletteWriteSelect = 0);

    /// A write to the sprite engine's fill inputs (attributes, patterns, NR #34-#39 / #75-#79, NR #4B) is about to be applied at `tstate` (the
    /// frame's T-state; negative: now): the rows the engine has filled by then keep the state they saw (POC 028: it fills paper row R
    /// during row R - 1 from about hc -21, in index order, one clock a sprite and 17 more for a drawn one)
    void SpriteStateWillChange(int64_t tstate = -1);
    /// Port #303B read now: the engine's passes that have started by now run first, the flags are those of the events before the read
    uint8_t ReadSpriteStatus();
    /// The machine's state was replaced (a state load): the passes before now are what the state holds, the frame is the loaded one's
    void RestartSpriteFrame();

    /// Where a CPU write of the border colour (port #FE) shows (zxnext.vhd 3600: port_fe_border takes port_fe_reg on the CPU clock's
    /// falling edge; zxula.vhd 420-450: the ULA takes the border colour at the load of each 8-pixel cell, every 14 MHz clock in the
    /// Pentagon timing; POC 028 scenario 54 measured 17 clocks from port_fe_border to the output and the cell grid). `clocks`: 28 MHz
    /// clocks of the write (the IORQ T-state of the OUT) from the line's first paper pixel; `cpuHalfClock`: the CPU clock's half period
    /// in 28 MHz clocks (4 at 3.5 MHz). Returns the first image sub-pixel (14 MHz, 0 = the grid's left edge, paper at 64) in the new colour
    static int64_t BorderEffectHalfPixel(int64_t clocks, bool pentagon, unsigned cpuHalfClock = 4);

    /// The T-state (base, from the frame start) at which visible line `y` (0-255) is complete
    uint32_t LineEndT(unsigned y) const;
    uint32_t GridFirstT() const;  ///< the T-state where the grid's line 0 starts

    /// region <Layer capture> (design-layer-capture.md)
    /// The per-layer record of the frame being drawn. Off: nothing is allocated and the renderer is called as before. Switching it
    /// on or off takes effect at the next frame start (InitFrame), on the emulator thread; callable from any thread.
    void SetLayerCapture(bool enabled);
    bool LayerCaptureEnabled() const { return _layerWanted.load(); }
    /// The last completed frame (null before the first one). The set is never written again while the caller holds it.
    std::shared_ptr<const NextLayer::Frame> LastLayerFrame() const;
    /// Frames completed since the capture was switched on
    uint64_t LayerFramesCaptured() const { return _layerFrames.load(); }
    /// Memory held by the two sets
    size_t LayerCaptureBytes() const { return _layerBytes.load(); }
    /// endregion

private:
    /// The layers' registers as nextpicturewindow.h reads them; false without a Next port decoder
    bool PictureWindowInputs(NextPictureWindow::Inputs& out) const;

    PortDecoder_Next* Decoder() const;
    void PrepareLayerFrame();
    void CompleteLayerFrame();
    void RenderLinesUpTo(unsigned lineExclusive);
    /// Draw the pixels before (line, x): the lines before `line` whole, `line` up to x
    void RenderUpTo(unsigned line, unsigned halfPixel);  // the line's 14 MHz pixels of the image (640 a line) before `halfPixel`
    void UpdateCopperGeometry();
    /// The border colour of the pixels being drawn: port #FE's as the ULA has it (the decoder stores the new value before the screen
    /// hears of the write, so the drawing keeps its own)
    uint8_t _border = 0;
    /// The border writes the drawing has not reached yet, at their image position (line * 640 + sub-pixel), ascending
    struct PendingBorder
    {
        uint32_t at = 0;
        uint8_t colour = 0;
    };
    static constexpr unsigned kPendingBorders = 64;
    PendingBorder _pendingBorder[kPendingBorders] = {};
    unsigned _pendingBorderHead = 0, _pendingBorderCount = 0;
    /// The image position where a CPU write of the border colour now shows; false when the drawing does not follow the beam (no
    /// ScreenHQ, turbo, before the first line) or the beam is past the grid (drawn up to its end first)
    bool BorderWritePosition(uint32_t& at);
    void QueueBorder(uint8_t border);
    /// Take the queued writes up to `at` (inclusive) into `_border`
    void TakeBordersUpTo(uint32_t at);
    void ClearPendingBorders() { _pendingBorderHead = _pendingBorderCount = 0; }
    mutable uint64_t _copperB = 0, _copperFrame7 = 0;                    ///< CopperClock = ((2 t + B) mod frame7) * 4, cached per raster
    mutable uint32_t _copperKey[4] = {};
    bool FramebufferReady() const;
    static constexpr unsigned kFrameWidth = NextPictureWindow::kFrameWidth * NextPictureWindow::kScale;    ///< 720
    static constexpr unsigned kFrameHeight = NextPictureWindow::kFrameHeight * NextPictureWindow::kScale;  ///< 576
    /// The frame row pair of grid line `line` (the frame row of the line's first copy)
    uint32_t* GridRow(uint32_t* fb, unsigned line) const;
    /// Fill frame rows [fromRow, toRow) with the outer border colour, or black outside the 60 Hz picture
    void FillOuterRows(uint32_t* fb, unsigned fromRow, unsigned toRow, uint32_t colour) const;

    mutable PortDecoder_Next* _decoder = nullptr;
    // The sprite engine in machine time (sprites.vhd): one pass a line on every line of the frame, drawn or not. The pass during grid line
    // g (from the grid's line 0, negative above it) fills spr_cur_vcount = wvc + 1: paper row R during row R - 1, the lines below the grid
    // and in the blank too (their flags count). Clocks are 28 MHz clocks from the frame's start
    struct SpritePasses
    {
        int64_t base = 0;     ///< the start of the pass of g = 0
        int64_t line = 0;     ///< a line
        int64_t frame = 0;    ///< the frame
        int first = 0;        ///< the frame's first pass (the first to start at or after its start)
        unsigned lines = 0;   ///< passes (lines) in the frame
    };
    SpritePasses _passes;
    int _passNext = 0;                 ///< the next pass to run
    bool _passFrameClosed = false;     ///< FinishSpriteFrame ran: the frame ended naturally, its late events carry over
    uint64_t _passCounter = 0;         ///< the frame counter the passes were set up for
    bool _passCounterValid = false;
    uint64_t _frameSeq = 1;
    NextSprites::LineBuffer _rowLine[NextVideoRenderer::kHeight];  ///< the last fill of each grid row
    uint64_t _rowSeq[NextVideoRenderer::kHeight] = {};             ///< the frame whose picture it is
    NextSprites::LineBuffer _passScratch;                          ///< the fill of a line no row shows
    std::vector<uint16_t> _passTicks;
    NextSprites::FillCursor _passCursor;  ///< where the engine stands in the pass _passCursorOf (AdvanceSpritePass)
    bool _passCursorValid = false;
    int _passCursorOf = 0;
    int64_t _passEnd = 0;              ///< when _passNext's fill ends (valid for _passEndEpoch / _passEndOf)
    uint32_t _passEndEpoch = ~0u;
    int _passEndOf = 0;
    bool _passEndValid = false;
    void SetupSpritePasses();
    int64_t PassStart(int g) const { return _passes.base + g * _passes.line; }
    int PassLimit() const { return _passes.first + static_cast<int>(_passes.lines); }
    /// spr_cur_vcount of pass g; `nextFrame`: its row is shown in the next frame (the last passes fill the top rows)
    unsigned PassVcount(int g, bool& nextFrame) const;
    int64_t PassEnd(int g);
    void RunSpritePass(int g, int64_t now);
    /// A write at machine clock `now` inside pass g: the engine runs to `now` with the state before it, the rest of the pass sees the write
    void AdvanceSpritePass(int g, int64_t now);
    void RunSpritePassesStartedBy(int64_t now);
    void RunSpritePassesEndedBy(int64_t now);
    /// The frame's natural end (InitFrame of the next one, every frame, drawn or not): the passes of the frame not run yet run now
    void FinishSpriteFrame();
    int64_t NowClock() { return static_cast<int64_t>(GetCurrentTstate()) * 8; }
    unsigned _nextLine = 0;
    // UpdateScreen's line end in CPU T-states, and what it was made from
    static uint32_t FirstCpuTAt(const EmulatorState& state, uint32_t baseT);
    uint32_t _lineEndCpuT = 0;
    unsigned _lineEndLine = ~0u;
    uint32_t _lineEndFirst = 0;
    uint32_t _lineEndPerLine = 0;
    uint32_t _lineEndClock = 0;
    unsigned _nextX = 0;  ///< the pixels of _nextLine already drawn (a MOVE of the copper drew up to its pixel)
    uint8_t _lastTimingClass = 2;
    uint8_t _lastSixty = 0;
    NextPictureWindow::FrameOrigin _origin;  ///< where the grid is in the frame, for the family of _lastTimingClass / _lastSixty
    bool _copperBound = false;

    std::atomic<bool> _layerWanted{false};
    bool _layerRecording = false;                 ///< this frame is being recorded (decided at the frame start)
    std::shared_ptr<NextLayer::Frame> _layerDraw; ///< the set the renderer writes (only the emulator thread touches it)
    std::shared_ptr<NextLayer::Frame> _layerLast; ///< the last completed set (readers copy the pointer under _layerMutex)
    mutable std::mutex _layerMutex;
    std::atomic<uint64_t> _layerFrames{0};
    std::atomic<size_t> _layerBytes{0};
};
