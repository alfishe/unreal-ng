#pragma once

/// @file evehostcard.h
/// @brief An FT812-compatible chip (the eve-emu library) on the TS-Conf
/// Z-Controller SPI hub: time conversion, event stepping, INT_N edges, the
/// picture latched at the chip's own frame rate, bus capture and TTD.
///
/// The boards differ only in where the chip comes from and how it is wired:
/// Vdac2Card (a real FT812 on the VDAC2 card) and the VDAC4 Tang FPGA core.
/// Design: docs/inprogress/2026-10-01-tsconf-vdac2/vdac2-integration-design.md
/// ("D-C") §5-§9; docs/inprogress/2026-11-15-tsconf-vdac4/design.md §5.1.
///
/// Picture (D-C §7). While the monitor shows the FT812 the card gives the chip
/// a frame buffer, converts each finished FT812 frame (ARGB8888) into the
/// emulator's RGBA8888 and hands it to the Screen as the external picture,
/// latched at the FT812's own frame end (its rate, not the machine's). While
/// the Evo is shown the chip draws nothing (all its timing still runs).
///
/// Time (D-C §5.2). TS-Conf time is the raster tact: 3.5 MHz, 71 680 per
/// frame, whatever the CPU turbo. The card keeps an absolute raster-tact
/// position (frame base + the tact inside the frame) and converts each
/// elapsed interval to FT812 system clocks exactly, carrying the remainder:
///   clocks = floor((tacts * f_sys + remainder) / 3 500 000)
/// so nothing drifts over a session. f_sys changes only through a bus access
/// (CLKSEL is accepted in SLEEP, behavior spec §2.2) and the card brings the
/// chip up to "now" before every access, so each interval is converted at
/// the frequency in force during it. While the chip's clock is stopped
/// (EveSystemClockHz = 0) time passes without clocks and the remainder is
/// dropped: the next clock edge after a restart has no relation to the old
/// phase.
///
/// The time inside the frame comes from the owner (PortDecoder_TSConf): the
/// TS-Conf engine's accounted position, which is the CPU's raster tact at a
/// port access and the DMA's position while a DMA_RAM_SPI transfer is being
/// accounted, so DMA bytes reach the chip at their own time. The frame base
/// advances in OnFrameEnd, which the engine calls once the old frame is
/// fully accounted.
///
/// Stepping. Every bus access first brings the chip to "now", which is exact
/// for everything the guest reads. The interrupt pin needs more: INT_N can
/// fall between two accesses (a swap, the coprocessor finishing). So the card
/// steps the chip from event to event (EveClocksToNextEvent) whenever it
/// advances, records each falling edge of INT_N with its raster tact, and
/// keeps the tact of the chip's next event: the TS-Conf interrupt controller
/// asks for edges after every instruction (TakeIntEdges), which costs one
/// comparison until that tact is reached (D-C §5.2, §6).
///
/// INT_N reaches the Evo only while the card shows the FT812 (msel = 1),
/// where it replaces the line interrupt; deciding that is the interrupt
/// controller's job (ITsConfLineSource). The card reports every edge.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "debugger/shadowcallstack.h"
#include "debugger/ttd/ttddisplayparticipant.h"
#include "emulator/io/spi/spidevice.h"
#include "emulator/platforms/tsconf/evedisplaylog.h"
#include "emulator/platforms/tsconf/tsconfhistory.h"
#include "emulator/platforms/tsconf/vdac2capture.h"

namespace ttd
{
struct TTDTimeField;
}
#include "emulator/platforms/tsconf/vdac2control.h"
#include "emulator/platform.h"
#include "sysdefs.h"

class EmulatorContext;
class ModuleLogger;
struct EveChip;
struct EveSwapEvent;

class TsConfDma;

class EveHostCard : public SpiDevice, public ttd::ITTDDisplayParticipant
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_IO;
    const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_GENERIC;
    ModuleLogger* _logger = nullptr;
    /// endregion </ModuleLogger definitions for Module/Submodule>

public:
    /// TS-Conf raster tacts per second (tsconfinterrupts.h)
    static constexpr uint64_t kRasterHz = 3'500'000;
    /// TS-Conf raster tacts per frame (tsconfinterrupts.h: 224 x 320)
    static constexpr uint32_t kFrameTacts = 71'680;

    /// The FT81x ROM: 0x1E0000..0x2FFFFF (behavior spec §1)
    static constexpr size_t kRomImageSize = 0x300000 - 0x1E0000;

    /// The card's own time, plain integers for snapshots / TTD (D-C §9.1)
    struct Time
    {
        uint64_t frameBase = 0;   // absolute raster tact of the current frame's tact 0
        uint64_t position = 0;    // absolute raster tact the chip has been advanced to
        uint64_t remainder = 0;   // tacts x f_sys not yet converted (< kRasterHz)
        uint64_t nextEvent = 0;   // absolute raster tact of the chip's next event (UINT64_MAX: none)
        uint8_t intAsserted = 0;  // INT_N low at `position`
    };

    /// Falling INT_N edges not yet taken by the interrupt controller
    static constexpr size_t kMaxPendingEdges = 16;

    /// What differs between the boards that host an FT812-compatible chip
    struct Params
    {
        const char* name = "EVE";                ///< log prefix ("VDAC2")
        const char* historyId = "eve";           ///< device history id (tsconfhistory.h)
        const char* historyLabel = "FT812 SPI transactions";
        uint32_t crystalHz = 8'000'000;          ///< the clock on the chip's X1 / X2 (CLKEXT)
        std::string romPath;                     ///< FT81x ROM image ("" = ROM reads as zeros)
        std::string capturePath;                 ///< .evr capture from power-on ("" = none)
        uint32_t lineBudgetMargin = 10;          ///< percent, 0..50
        uint32_t model = 0;                      ///< EveModel (0 = EVE_MODEL_FT812)
        bool drawThread = false;                 ///< draw on the library's renderer thread (EveSetAsyncDrawing)
        uint32_t drawThreads = 1;                ///< threads drawing lines (EveSetDrawThreads); 0: by the host's cores
        bool gpu = false;                        ///< draw on the GPU where it can (EveSetGpuDrawing); the CPU otherwise
    };

    /// `rasterInFrame` returns the raster tact inside the current frame
    /// (0..kFrameTacts) the owner has reached
    EveHostCard(EmulatorContext* context, std::function<uint32_t()> rasterInFrame, Params params);
    ~EveHostCard() override;

    EveHostCard(const EveHostCard&) = delete;
    EveHostCard& operator=(const EveHostCard&) = delete;

    /// The library created the chip (it fails only without a decoder the
    /// build requires, which ENABLE_VDAC2 configures)
    bool IsReady() const { return _chip != nullptr; }
    /// The ROM image was found and loaded
    bool HasRom() const { return !_rom.empty(); }

    /// Power-on of the card: the FT812 comes up as after power is applied
    /// (sleep, internal oscillator), the time base restarts at the owner's
    /// current position
    virtual void PowerOn();

    /// The Evo's reset button (nothing by default: the chip has its own reset)
    virtual void Reset() {}

    /// Before the chip is touched off its bus (a capture's start and end): wait until nothing else uses it (the
    /// VDAC4's ESP job hosting the FT812 on its worker thread). Nothing by default
    virtual void WaitChipIdle() {}

    /// The engine closed its frame: advance to the frame's end, then move the
    /// frame base on
    virtual void OnFrameEnd();

    /// The machine goes away (the decoder's BeforeRelease, before the Screen and the CPU are released): the renderer
    /// thread stops, so it presents nothing into them; the drawing stays on this thread from here on
    void BeforeRelease();

    /// Bring the chip up to the owner's current raster position
    void Synchronize();

    /// The monitor shows the FT812 (msel latched) or the Evo. The owner
    /// calls it at each machine frame end; a change switches the Screen's
    /// external picture on or off
    virtual void SetShowing(bool showing);
    bool IsShowing() const { return _showing; }
    /// The latest FT812 picture (RGBA8888), its size; empty before the first frame
    const std::vector<uint8_t>& Picture() const { return _picture; }
    uint16_t PictureWidth() const { return _pictureWidth; }
    uint16_t PictureHeight() const { return _pictureHeight; }
    /// FT812 frames latched to the Screen since the card was fitted
    uint64_t LatchedFrames() const { return _latchedFrames.load(); }
    /// The chip draws on its renderer thread now (Params::drawThread, not while capturing or in a TTD replay)
    bool DrawingOnThread() const { return _async; }
    /// Frames left undrawn while the renderer is behind (turbo: DropWhenBehindWanted)
    bool DroppingWhenBehind() const { return _dropWhenBehind; }
    /// Threads drawing the FT812's lines (Params::drawThreads, or the count chosen by the host's cores)
    uint32_t DrawThreads() const { return _drawThreads; }

    /// region <Bus capture (.evr replay stream, vdac2-test-corpus.md §4)>
    /// Start writing everything on the FT812's bus to `path`. On a running
    /// chip the stream begins with the chip's whole state, so it replays
    /// from that point. Replaces a capture in progress
    bool StartCapture(const std::string& path, std::string* error = nullptr);
    /// Finish the stream (the end record, the file closed); false when none ran
    bool StopCapture();
    bool IsCapturing() const { return _capture.IsOpen(); }
    /// What the current or the last capture wrote
    Vdac2Capture::Stats GetCaptureStats() const { return _capture.GetStats(); }
    /// The bus capture writes a host file: not while time travel replays
    /// history (FR-20; that traffic was captured when it happened)
    bool CaptureLive() const;
    /// The .evr header's chip model for this card's chip
    uint32_t CaptureChipModel() const;
    /// endregion

    /// region <Display log (evedisplaylog.h, docs/emulator/analysis/display-log.md)>
    /// Start logging the display list swaps into an empty ring of `capacity` events (the chip's swap observer on).
    /// `hazards`: also the RAM_G hazards, each frame's drawing reads against the writes of the same frame (the chip's
    /// RAM_G access tracking on: every frame drawn, on the CPU; the card follows the host's writes to name their PC).
    /// The emulation thread, or with the CPU held: on the VDAC4 the ESP's job is waited for first
    void StartDisplayLog(size_t capacity, bool hazards = false);
    /// Stop logging (the observer off); the log stays readable
    void StopDisplayLog();
    /// Forget the logged events and totals (stays on or off). Any thread
    void ClearDisplayLog() { _displayLog.Clear(); }
    /// The log's state and its newest `last` events. Any thread
    EveDisplayLog::Snapshot DisplayLogSnapshot(size_t last) const { return _displayLog.GetSnapshot(last); }
    /// Walk the shown (or the pending) display list as the drawing does, up to `max` steps, the chip brought up to the
    /// owner's position first. The emulation thread or with the CPU held; false without a chip
    bool WalkDisplayList(bool shown, size_t max, EveDisplayListWalk& out);
    /// The list the log kept for event `seq` (byFrame false) or for FT812 frame `at` (byFrame true). Any thread
    std::optional<EveDisplayLog::ListAt> DisplayLogList(bool byFrame, uint64_t at) const
    {
        return byFrame ? _displayLog.ListOfFrame(at) : _displayLog.ListOfEvent(at);
    }
    /// Walk a kept list as the drawing would now (the bitmap handles are the drawing's current ones), up to `max`
    /// steps. The emulation thread or with the CPU held; false without a chip
    bool WalkKeptList(const EveDisplayLog::KeptList& list, size_t max, EveDisplayListWalk& out);
    /// endregion

    /// region <Line budget metrics (line-budget-metrics.md, line-budget-model.md)>
    /// The soft budget: percent below the line period (0..50; [VDAC2] LineBudgetMargin).
    /// Any thread; frames finished from the next one on use it
    void SetLineBudgetMargin(uint32_t percent);
    uint32_t LineBudgetMargin() const { return _lineBudgetMargin.load(); }
    /// Draw (and so measure) every FT812 frame, also while the monitor shows the
    /// Evo or turbo skips frames. Off: only shown, drawn frames have metrics.
    /// Nothing the guest sees depends on it; it costs the drawing time. Any
    /// thread; takes effect at the card's next advance
    void SetMeasureAlways(bool on);
    bool MeasureAlways() const { return _measureAlways.load(); }
    /// The metrics now: the last finished frame's block, its lines if asked, and
    /// the frame in flight if asked (that one brings the chip up to the machine's
    /// position: emulation thread or a stopped machine only)
    void ReadFrameMetrics(Vdac2Control::FrameMetrics& out, bool withLines, bool inFlight);
    /// The GPU's statistics for ReadFrameMetrics (read there from a copy: it may run on any thread, the renderer's
    /// too), the device it found or why the CPU took over into the log once. On the thread that drives the card, or
    /// with the machine stopped; it never waits for the renderer (its counts as of the last operation it finished).
    /// OnFrameEnd calls it every kGpuCheckFrames machine frames
    void CheckGpu();
    /// The metrics of the picture the monitor shows now (line-budget-metrics.md
    /// §3.3): kept when the card publishes a picture - an FT812 frame latched to
    /// the Screen (while measure-always is on), a TTD-composed picture (a frame
    /// target: the frame that finished last; a moment inside a frame: plus the
    /// lines of the frame in flight drawn so far). False while the monitor shows
    /// the Evo or before the first one. Any thread
    bool PresentedFrameMetrics(Vdac2Control::FrameMetrics& out) const;
    /// endregion

    /// Falling edges of INT_N up to raster tact `rasterInFrame` of the
    /// current frame, oldest first, as tacts of the current frame (an edge
    /// carried over from the frame before reads as 0). Advances the chip
    /// first when its next event is due. Taken edges are forgotten
    virtual size_t TakeIntEdges(uint32_t rasterInFrame, uint32_t* out, size_t max);
    /// What TakeIntEdges looks at before it does anything: it gives nothing and changes nothing while `*hold`
    /// (a card that holds INT_N while another thread may use the chip; null: never), or while `*edgeCount == 0`
    /// and `*frameBase + rasterInFrame < *nextEvent` (null pointers: no FT812 in this build)
    virtual void IntEdgeWatch(const bool*& hold, const uint64_t*& frameBase, const uint64_t*& nextEvent,
                              const size_t*& edgeCount) const;

    /// region <SpiDevice>
    void select(bool selected) override;
    uint8_t exchange(uint8_t mosi) override;
    /// One whole SPI transaction (select, `count` bytes, deselect) at the current time: what select / exchange /
    /// select do byte by byte, with the clock caught up once and the next event planned once (no time passes
    /// inside a transaction). `miso` may be null. A capture or a device history takes the byte path
    void Transaction(const uint8_t* mosi, uint8_t* miso, size_t count);
    /// `count` 32-bit words (little-endian bytes) at `address`, `address` + 4, ... (22-bit addresses), one write
    /// transaction each: the words in RAM_G go in one pass (EveWriteRamGWords), the others as transactions
    void WriteWords(uint32_t address, const uint8_t* words, size_t count);
    /// endregion

    /// region <TTD (line-budget-metrics.md §3.4)>
    /// Card state: the card's time, the INT edges not yet taken, what the monitor
    /// shows, and the chip's control state (EveSaveState, the metrics block in it).
    /// Fixed size for the card's lifetime
    size_t TtdStateSize() const;
    void TtdSaveState(uint8_t* dst) const;
    /// The blob's absolute raster times (frameBase, position, nextEvent): time fields of the card's TTD state
    static std::vector<ttd::TTDTimeField> TtdTimeFields();
    /// False when the blob is not this card's (version, or the chip refused its state)
    bool TtdLoadState(const uint8_t* src);
    /// The chip's memory regions (RAM_G, both display lists, REG, CMD, SPECIAL,
    /// INFLIGHT) in region order, zero runs of 64+ bytes dropped (format in
    /// vdac2card.cpp, vdac2-integration-design.md §9.1). TtdMemorySize: the
    /// worst case; TtdSaveMemory returns the bytes written (a variable-size TTD
    /// blob). Restored before the card state
    size_t TtdMemorySize() const;
    size_t TtdSaveMemory(uint8_t* dst) const;
    /// False when the blob is not a valid memory blob (the regions may be partly written)
    bool TtdLoadMemory(const uint8_t* src);
    /// The memory blob's 8-byte header with no tokens: the blob when the TTD
    /// engine keeps the regions themselves (TtdLoadMemory refuses it, leaving
    /// the memory to the engine's restore)
    static void TtdSaveMemoryHeader(uint8_t* dst);
    /// One region's tokens of the memory blob (zero runs of 64+ bytes dropped) written at @p out: the end of what
    /// was written. Scans by 8-byte words (a seek's live snapshot saves the chip's 1.1 MB this way)
    static uint8_t* TtdEncodeZeroRuns(const uint8_t* p, size_t size, uint8_t* out);
    /// Hashes of what each blob holds (divergence checks)
    uint64_t TtdStateHash() const;
    /// Blank what TtdSaveState wrote that is no chip state: the chip's line cost metrics (EveStateMetricsRange)
    void TtdMaskNonState(uint8_t* state, size_t size) const;
    uint64_t TtdMemoryHash() const;

    /// ITTDDisplayParticipant: the machine frames a replay needs before the target frame so that two FT812
    /// frames (the one shown or in flight and the one under it) start after its checkpoint: at least 1 (an FT812
    /// frame of ~16.9 ms in a 20.5 ms machine frame), more for a mode whose frame is longer;
    /// inside a frame the picture is the FT812 frame drawn up to the position
    unsigned TTDLeadInFrames() const override;
    void TTDPrepareComposedPicture(bool frameTarget) override;
    /// Two FT812 frames completed since the last state load: every line the composed picture shows was drawn
    /// by the replay, none is left from before the checkpoint
    bool TTDComposedPictureComplete() const override;
    /// endregion

    const Time& GetTime() const { return _time; }
    /// "Now" is `tact` until unpinned (kNotPinned): accesses made off the owner's thread (the VDAC4 ESP's job,
    /// which runs at the moment it was posted) take that time instead of the owner's live position
    static constexpr uint64_t kNotPinned = UINT64_MAX;
    void PinNow(uint64_t tact) { _pinnedNow = tact; }
    /// The chip, for the inspection API of eve/eve.h (nullptr if not ready)
    EveChip* Chip() const { return _chip; }

protected:
    /// The log prefix and the board parameters
    const Params& GetParams() const { return _params; }
    /// The owner's current position, absolute raster tacts (the pinned tact while one is pinned)
    uint64_t Now() const { return _pinnedNow != kNotPinned ? _pinnedNow : OwnerNow(); }
    /// The owner's live position, pinned or not (the owner's thread)
    uint64_t OwnerNow() const { return _time.frameBase + _rasterInFrame(); }
    /// Forget the INT_N edges not taken yet (edges of a time nobody sampled the pin: INT_N held inactive)
    void DropIntEdges() { _edgeCount = 0; }
    /// PowerOn as of an earlier tact `at` (<= Now()): the chip runs from there on the next access or Synchronize
    void PowerOnAt(uint64_t at);
    EmulatorContext* Context() const { return _context; }

private:
    void LoadRom();
    void AdvanceTo(uint64_t absoluteRaster);
    /// Look at INT_N after the chip moved or was accessed at tact `at`
    void SampleInt(uint64_t at);
    /// The tact of the chip's next event, from the current position
    void PlanNextEvent();
    /// The chip finished a frame: present it while showing
    void OnChipFrame();
    /// Size the buffers for the chip's current mode and give it the output
    /// (drawing only while showing); true when the picture size changed
    /// @p catchUp false (right after a state load): the output's settings only; the lines the chip owes are
    /// drawn with them at its next catch-up (the first write that changes a drawing input, a frame event), with
    /// the same inputs as now (EveSetOutputAfterLoad)
    bool ConfigureOutput(bool catchUp = true);
    /// Tell the Screen what the monitor shows now (the FT812 picture or the Evo)
    void PublishPicture();
    /// The chip should draw its next frame
    bool Drawing() const;
    /// The chip's frame buffer (ARGB8888) into the presented picture (RGBA8888)
    void ConvertFrameToPicture();
    /// The frame converted into `out` (and `copy` when not null), `pixels` of it
    void ConvertFrame(uint8_t* out, uint8_t* copy, size_t pixels) const;
    /// The finished frame into the picture and, unless a TTD replay composes the pictures, latched into the present
    /// queue (Screen::LatchExternalFrame), on the emulation thread
    void PresentPicture();
    /// The same on the renderer thread: the machine frame and the fraction of it where the FT812's frame ended
    void PresentPicture(uint64_t frameNumber, float fraction);
    void PresentPicture(const void* stamp);  // Screen::ExternalFrameStamp, or null
    /// The machine frame and position now, for the FT812 frame the chip ends next (the renderer presents it later
    /// and must not read the CPU or the frame counter)
    void StampNextFrame();
    /// The drawing on the renderer thread when wanted (Params::drawThread), on this thread for a capture
    /// (it hashes the frame buffer at the frame event) and a TTD replay (it composes pictures from it)
    bool AsyncWanted() const;
    void ConfigureAsync();
    /// Turbo with the renderer on: the frames that start while the renderer is behind are left undrawn
    /// (EVE_DROP_WHEN_BEHIND) and OnFrameEnd does not wait for it, so the drawing does not hold the emulation back.
    /// Not for a capture, a TTD replay (both draw on this thread) or measure-always (it measures every frame)
    bool DropWhenBehindWanted() const;
    /// The lines that replay the display list's recorded walk drawn on the GPU (Params::gpu, EveSetGpuDrawing): the
    /// same picture; the CPU where the build, the machine (no Vulkan GPU) or the chip (the VDAC4 profile) has none,
    /// and while measuring every frame (the line costs are the CPU's measure)
    bool GpuWanted() const;
    void ConfigureGpu();
    /// Without the renderer the GPU's lines reach _chipFrame at a barrier: before this thread reads the frame
    void TakeGpuLines();
    /// The renderer finished a frame (on its thread): present it as OnChipFrame does
    static void OnRendererFrame(void* user, uint64_t frame, int drawn);
    /// A thread the library started (EveSetThreadStart: the renderer, a line worker, the GPU device's), on itself:
    /// named, and the Supporting role (threadhelper.h) - the emulation waits for the renderer and the line workers
    /// every frame, and a busy macOS wakes a default-QoS thread tens of milliseconds late; one band below the GUI
    /// thread, which presents the picture
    static void OnLibraryThread(void* user, const char* role);

    EmulatorContext* _context;
    Params _params;
    std::function<uint32_t()> _rasterInFrame;
    /// The FT812 SPI transactions (tsconfhistory.h): the one in progress goes in at its deselect
    Vdac2History _history;
    Vdac2Record _transaction;
    uint32_t _transactionBytes = 0;   ///< bytes of the open transaction (0: none open)
    void HistoryByte(uint8_t mosi, uint8_t miso);
    /// The wait accounting (pollmonitor.h): the open transaction decoded while it is on, from the CPU's side only
    /// (not the VDAC4 ESP's job). A register read of 1..4 bytes is reported at the deselect
    bool _pollOpen = false;
    bool _byteWatch = false;  ///< _pollOpen || _hazardsOn: the byte path tests one flag
    bool _hazardsOn = false;  ///< the RAM_G hazard check runs (here: Drawing() reads it at every advance)
    uint32_t _pollBytes = 0;
    uint32_t _pollAddress = 0;
    uint32_t _pollValue = 0;
    void PollByte(uint8_t mosi, uint8_t miso);
    void PollDeselect();
    /// The display log: the chip's swap observer while it is on (the thread that advances the chip)
    EveDisplayLog _displayLog;
    bool _displayLogOn = false;
    static void OnSwap(void* user, const EveSwapEvent* event);
    void RecordSwap(const EveSwapEvent& event);
    std::vector<uint32_t> _swapWords;  ///< RecordSwap's copy of the shown list (RAM_DL words)
    /// The RAM_G hazard check (StartDisplayLog hazards; its state at the end of the class, off the hot members): the
    /// chip's per-frame access maps, read at each frame event, and the host's RAM_G writes since the last one (the
    /// byte path follows each transaction). Out of line: the byte path keeps its size while the check is off
    UNREAL_NOINLINE void HazardSelect(bool selected);
    UNREAL_NOINLINE void HazardByte(uint8_t mosi);
    UNREAL_NOINLINE void RecordRamGAccess();
    /// The machine frame and raster tact of a chip clock (the clock-to-raster anchor; the log on)
    void StampMachineTime(uint64_t clock, EveDisplayLog::Entry& entry);
    /// Where the chip's clock meets the raster while the log is on: `clock` was reached at raster tact `raster` with
    /// `remainder` (Time::remainder) at `hz`, so a clock c is at raster + ceil(((c - clock) x kRasterHz - remainder) / hz)
    struct ClockAnchor
    {
        uint64_t raster = 0;
        uint64_t clock = 0;
        uint64_t remainder = 0;
        uint64_t hz = 0;
    } _anchor;
    void SetAnchor(uint64_t raster, uint64_t remainder);
    uint64_t RasterOfClock(uint64_t clock) const;
    std::vector<uint8_t> _rom;
    EveChip* _chip = nullptr;
    Time _time;
    uint64_t _pinnedNow = kNotPinned;
    uint64_t _edges[kMaxPendingEdges] = {};
    size_t _edgeCount = 0;

    // Picture: the chip draws ARGB8888 into _chipFrame; _picture is the RGBA
    // copy the Screen presents
    bool _showing = false;
    bool _drawing = false;         // the chip was told to draw (EveSetOutput)
    bool _captureInFlight = false; // a capture started inside the frame now drawn: its picture is not all replayable
    bool _outputSet = false;       // EveSetOutput was called once
    bool _owedFromLoad = false;    // TtdLoadState left the frame's lines owed (until the next advance)
    uint64_t _chipFrames = 0;      // EveCompletedFrames seen last
    uint64_t _chipFramesAtLoad = 0;  // EveCompletedFrames right after the last TtdLoadState
    std::atomic<uint64_t> _latchedFrames{0};
    std::vector<uint32_t> _chipFrame;
    std::vector<uint8_t> _picture;
    uint16_t _pictureWidth = 0;
    uint16_t _pictureHeight = 0;
    // The drawing on the library's renderer thread: it presents the frames (OnRendererFrame), the buffers
    // above are resized only after it is idle (EveSetOutput waits, ConfigureOutput waits first)
    bool _async = false;
    uint32_t _drawThreads = 1;
    /// The renderer's frame ends queued at the previous machine frame end: OnFrameEnd waits for those only, so the
    /// renderer draws the frames of the machine frame just run while the next one runs (MainLoop::Park settles all)
    uint64_t _frameEndsAtLastEnd = 0;
    bool _dropWhenBehind = false;  // EveSetFrameDrop(EVE_DROP_WHEN_BEHIND) is set (DropWhenBehindWanted)
    std::atomic<bool> _gpu{false}; // EveSetGpuDrawing is on (GpuWanted)
    std::string _gpuUnavailable;   // why EveSetGpuDrawing refused it (not asked again; written under _gpuStatsLock)
    bool _gpuDeviceLogged = false;
    bool _gpuFailureLogged = false;
    uint32_t _gpuCheckFrames = 0;  // machine frames since CheckGpu
    mutable std::mutex _gpuStatsLock;
    Vdac2Control::FrameMetrics::GpuDraw _gpuStats;  // as of the last CheckGpu (wanted, on, why filled at the read)
    /// Machine frames between two CheckGpu (about five seconds at 50 Hz: the log learns the device or a failure)
    static constexpr uint32_t kGpuCheckFrames = 256;
    static void SettleFrames(void* card);
    /// Screen::CatchUpExternalPicture: the picture of this moment, the FT812 frame in flight drawn up to the CPU
    static void CatchUpPicture(void* card);
    std::atomic<bool> _asyncPresent{false};  // _showing as of the last output setup, for the renderer
    // Where in the machine's time each FT812 frame ended, by its EveCompletedFrames count: written on the emulation
    // thread before the chip steps that end it (so before the frame end is queued), read by the renderer. The
    // renderer is at most a few frames behind (the library's frames-ahead limit), well inside the ring; with frames
    // left undrawn in turbo, at most kTurboFramesBehind plus one machine frame's (OnFrameEnd). Raw values (a store
    // each per write: it runs at every advance); the renderer divides
    struct FrameStamp
    {
        std::atomic<uint64_t> frameNumber{0};
        std::atomic<uint64_t> position{0};  // Z80::t (low 32 bits) and the machine frame's length (high 32 bits)
    };
    static constexpr size_t kFrameStamps = 64;
    /// Frame ends the renderer may be behind at a machine frame end while frames are left undrawn (turbo): far more
    /// than it is behind at any emulation speed (the library holds the producer back after two drawn frames, and
    /// the frames it leaves undrawn are cheap), half the stamps' ring
    static constexpr uint64_t kTurboFramesBehind = kFrameStamps / 2;
    FrameStamp _frameStamps[kFrameStamps];

    // [VDAC2] CaptureFile: the bus traffic as an .evr replay stream; while
    // capturing, the chip draws every frame so the stream carries frame hashes
    Vdac2Capture _capture;

    // Set from any thread (automation, the debugger window); the emulation thread
    // applies them: the margin at the next FT812 frame end, the drawing switch at
    // the next advance
    std::atomic<uint32_t> _lineBudgetMargin{10};
    std::atomic<bool> _measureAlways{false};

    /// What PresentedFrameMetrics answers; written on the emulation thread
    void KeepPresentedMetrics(bool withInFlight);
    mutable std::mutex _presentedLock;
    Vdac2Control::FrameMetrics _presented;
    bool _presentedKnown = false;

    /// The RAM_G hazard check's state (HazardSelect, HazardByte, RecordRamGAccess)
    std::vector<uint8_t> _ramGAccess;  ///< an EveRamGAccess
    std::vector<EveDisplayLog::RamGWrite> _ramGWrites;
    EveDisplayLog::RamGWrite _ramGWrite;  ///< the transaction being followed
    uint32_t _ramGBytes = 0;              ///< its bytes so far
    uint32_t _ramGHeader = 0;             ///< its first three bytes
    TsConfDma* _tsDma = nullptr;          ///< the TS-Conf DMA (an SPI transfer running), when the decoder has one
    static constexpr size_t kMaxRamGWritesPerFrame = 65536;

    /// The Z80's open calls while the display log is on: the callers of a host request's and a RAM_G write's PC
    ShadowCallStack _calls;
};
