#pragma once

/// @file vdac4bomzh.h
/// @brief The Quake II FPGA core ("bomzh-3D", personality 0x51 'Q') the VDAC4 Tang runs after core_load("Q2").
///
/// Port of Quake-II-for-ZX-Evolution-VDAC4 `gpu/rtl/bz_top.sv` (MIT, Andrew Lazarev) as the ESP sees it over the
/// LINK; the drawing is the core's C model (3rdparty/bomzh, the reference its RTL is checked against).
/// Design: docs/inprogress/2026-11-15-tsconf-vdac4/quake2.md.
///
/// LINK map (byte addresses of 32-bit words):
///   0x00 ID "VDC4"   0x04 VERSION 0x51010004 (core 0.04)   0x08 STATUS {rd_busy, M_SEL now, armed, boot_req, mem_ready,
///   bad_cmd, fifo_ovf}   0x0C FIFO_FREE   0x10 FRAMES   0x14 EVO_PAGE   0x18 EVO_BYTES   0x1C FREE_GRAY
///   {0x47, gray(FIFO_FREE)}   0x3C SCRATCH   0x84 SIZE {0x535A, size}   0x88 RD_ADDR   0x8C RD_LEN (starts the copy
///   into the window)   0x90 MARK   0xEC SD_TRAIN   0xF0 BOOT   0x1000..0x1FFC the 4 KB read window
///   0x40000..0x7FFFC the command queue (2048 words).
///
/// Timing (SetClock): a command waits in the queue until the core is free, then the model draws it at once and the
/// core stays busy for the cycles the RTL takes (a formula over the model's work counters, fitted to the RTL
/// testbench, quake2.md §8.4); FRAME then waits for the next frame of the 720p60 output (swap_ack). So FIFO_FREE,
/// FRAMES, MARK and bad_cmd lag the ESP's writes as on the board and the ESP waits for queue space. Without a clock
/// every command runs when its last word arrives (FIFO_FREE stays 2048). An SDRAM copy into the window is done when
/// RD_LEN is written (rd_busy stays 0), after the commands the core finished by then. WRITE data goes to the queue in
/// pieces as it comes (the core streams it to SDRAM as well).
///
/// Back to slot 0 (boot_req): BOOT written over the LINK; the Evo's reset (the FT812 RST_PULSE 68 00 00 the Evo
/// BIOS sends over the SPI); or M_SEL was 1 and is now 0 with the Evo's SPI quiet for 0.5 s. The Evo's other SPI
/// traffic (bz_evo_in, SDRAM uploads from the Evo) is not used by Quake II and is not modelled.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

struct bz_s;
class Vdac4EspStateWriter;
class Vdac4EspStateReader;

class Vdac4BomzhCore
{
public:
    /// The core's VDAC4 mark (UserCode 0x564434 'Q') and its LINK VERSION word
    static constexpr uint32_t kUserCode = 0x5644'3451;
    static constexpr uint32_t kVersion = 0x5101'0004;
    /// The board's SDRAM (8 MB)
    static constexpr uint32_t kMemoryBytes = 8u << 20;
    /// The command queue in BSRAM
    static constexpr uint32_t kQueueWords = 2048;
    /// The largest picture taken from SETUP (the core's HDMI mode is 424 x 240)
    static constexpr int kMaxWidth = 1024;
    static constexpr int kMaxHeight = 768;

    Vdac4BomzhCore();
    ~Vdac4BomzhCore();
    Vdac4BomzhCore(const Vdac4BomzhCore&) = delete;
    Vdac4BomzhCore& operator=(const Vdac4BomzhCore&) = delete;

    /// The model has its SDRAM (allocation can fail)
    bool IsReady() const { return _model != nullptr; }

    /// The core as a fresh bitstream has it (core_load): SDRAM zero, every register and table at reset
    void Reset();

    /// region <State (TTD)>
    /// The SDRAM (kMemoryBytes; null without a model): the TTD region Vdac4Q2Sdram, recorded apart from Save. TTD
    /// stores it at the VDAC4 ESP's keyframes only and computes it again in between: every write to it comes from a
    /// LINK write of the ESP's app, which the ESP's journal replays (ttd-design.md §11)
    uint8_t* Memory();
    /// Everything but the SDRAM: the model's registers and on-chip tables, the LINK registers, the RD window, the
    /// command being received and the WRITE stream in flight. Plain little-endian bytes
    void Save(Vdac4EspStateWriter& out) const;
    /// Save's bytes back; false (the core unchanged) when they are not a state of this core
    bool Load(Vdac4EspStateReader& in);
    /// The part of the state the Evo side moves (M_SEL, the Evo's SPI, the reset rule's timer, boot_req), apart:
    /// no LINK write of the ESP touches it but boot_req, so TTD stores it at every capture while the ESP's replay
    /// gives the rest. LoadEvoSide: false (the core unchanged) when the bytes are not SaveEvoSide's
    void SaveEvoSide(Vdac4EspStateWriter& out) const;
    bool LoadEvoSide(Vdac4EspStateReader& in);
    /// A hash of Save's bytes: a replay that computed the state again checks it reached the recorded one
    uint64_t StateHash() const;
    /// Counts the changes that can alter the shown picture (FRAME, SETUP, a WRITE over the shown frame, drawing where
    /// the frames or z overlap it): equal counts, the same ShownPicture
    uint64_t ShownSerial() const { return _shownSerial; }
    /// endregion

    /// The time the core runs by, in ns (the ESP's clock: the writes and reads of the queue are the ESP's). Empty:
    /// no timing, a command runs when its last word arrives
    void SetClock(std::function<uint64_t()> nowNs);
    /// The core's clock (clk_mem, 60.75 MHz) and its 720p60 output's frame
    static constexpr uint64_t kCoreHz = 60'750'000;
    static constexpr uint64_t kOutputFrameCycles = kCoreHz / 60;
    /// The core runs the queue up to now: what it finished by then is in SDRAM and the registers. Reads and writes
    /// of the LINK do it themselves; a state taken at another time (TTD) does it first. The state a time gives does
    /// not depend on the calls before it (a replay that reads nothing reaches the same state)
    void Advance();

    /// Reads of FIFO_FREE, FREE_GRAY, FRAMES, MARK and STATUS run the queue up to now first
    uint32_t LinkRead(uint32_t address);
    void LinkWrite(uint32_t address, uint32_t value);
    /// The clock's time now, in ns (UINT64_MAX without a clock)
    uint64_t ClockNs() const { return _clock ? _clock() : UINT64_MAX; }
    /// LinkWrite as it runs at `nowNs` (ClockNs taken then): a TTD replay hands the ESP's writes to another thread,
    /// which runs them later in the same order. The clock is not called
    void LinkWriteAt(uint32_t address, uint32_t value, uint64_t nowNs);

    /// M_SEL as the core samples it (the Evo's plugin shows the Tang's picture: the reset rule's arming)
    void SetMsel(bool msel, uint64_t nowMs);
    /// One byte of the Evo's SPI to the Tang, and the end of the transfer
    void EvoByte(uint8_t mosi, uint64_t nowMs);
    void EvoDeselect(uint64_t nowMs);
    /// boot_req: the BL616 loads slot 0 now. `nowMs` checks the M_SEL idle rule first
    bool BootRequested(uint64_t nowMs);

    /// FRAME commands executed (the FRAMES register); a new one means a new picture
    uint32_t Frames() const { return _frames; }
    /// The shown picture as RGBA8888 (W x H from SETUP); false while there is none (no SETUP yet, or a size
    /// over kMaxWidth x kMaxHeight)
    bool ShownPicture(std::vector<uint8_t>& rgba, uint16_t& width, uint16_t& height) const;

    /// For the automation surfaces
    struct Stats
    {
        uint64_t words = 0;         ///< words written into the queue
        uint64_t commands = 0;      ///< commands executed
        uint64_t badWords = 0;      ///< words dropped as not a command
        uint32_t frames = 0;
        uint32_t mark = 0;
        uint32_t width = 0, height = 0;
        bool badCommand = false;
        bool bootRequest = false;
        // Timing (SetClock); not state: counted since the model was made
        uint32_t queued = 0;        ///< words in the queue now (FIFO_FREE = 2048 - queued)
        uint64_t busyCycles = 0;    ///< core cycles spent drawing (60.75 MHz)
        uint64_t swapCycles = 0;    ///< core cycles FRAME waited for the output frame
        uint64_t overflows = 0;     ///< words written while the queue was full (kept: the board drops them)
    };
    Stats GetStats() const;

private:
    void Push(uint32_t word);
    /// A command (or a piece of WRITE data with its header) is whole: into the queue, then the core runs
    void Enqueue(const uint32_t* words, uint32_t count, uint32_t linkWords);
    void FlushWrite();
    /// The core runs the queue up to `now` (core cycles; UINT64_MAX: everything)
    void AdvanceTo(uint64_t now);
    /// Runs one command of the queue; its cost in core cycles
    uint64_t Execute(const uint32_t* words, uint32_t count);
    /// The ESP's time as core cycles (UINT64_MAX without a clock)
    uint64_t NowCycles() const;
    /// Words in the queue and being received
    uint32_t QueuedWords() const;
    void CopyToWindow(uint32_t bursts);
    /// The SETUP's frames and z overlap one another (a draw may change the shown frame)
    void UpdateAliasing();

    bz_s* _model = nullptr;
    std::vector<uint32_t> _pending;  ///< the command being received (not WRITE data)
    uint32_t _need = 0;              ///< its length, 0 until known
    // WRITE data streamed into SDRAM
    uint32_t _writeLeft = 0;
    uint32_t _writeAddress = 0;
    std::vector<uint32_t> _writeChunk;
    // The queue: whole commands and WRITE pieces the core has not run yet, each with the time its last word came
    struct Entry
    {
        uint32_t words = 0;
        uint32_t linkWords = 0;      ///< the words of the ESP it holds (a WRITE piece's header is the model's own)
        uint64_t arrival = 0;        ///< core cycles
    };
    std::deque<Entry> _entries;
    std::deque<uint32_t> _queue;     ///< their words, in order
    uint32_t _queuedLink = 0;        ///< the entries' linkWords
    uint32_t _writeHeader = 0;       ///< the WRITE header's words, counted with its first piece
    uint64_t _busyUntil = 0;         ///< the core is free from here (core cycles)
    uint64_t _lastArrival = 0;
    uint64_t _clockOffset = 0;       ///< added to the ESP's time: it went back (an ESP reboot), the core's did not
    std::vector<uint32_t> _running;  ///< the command Execute runs (not state)

    uint32_t _frames = 0;
    uint32_t _scratch = 0;
    uint32_t _size = 0;
    uint32_t _evoPage = 1;
    uint32_t _rdAddress = 0;
    uint32_t _window[1024] = {};
    bool _badCommand = false;
    bool _bootRequest = false;
    bool _armed = false;
    bool _msel = false;
    uint64_t _quietSinceMs = 0;      ///< the last M_SEL = 1 or Evo SPI byte
    // The Evo's transfer in flight (RST_PULSE 68 00 00)
    uint32_t _evoBytes = 0;
    uint8_t _evoFirst = 0;
    bool _evoRestZero = true;

    uint64_t _words = 0;
    uint64_t _commands = 0;
    uint64_t _badWords = 0;

    // Not state: derived from it (Load computes them again) or the recording's
    bool _aliased = false;           ///< UpdateAliasing
    uint64_t _shownSerial = 0;
    std::function<uint64_t()> _clock;
    bool _pinned = false;            ///< LinkWriteAt: NowCycles is _pinnedNs's
    uint64_t _pinnedNs = 0;
    uint64_t _busyCycles = 0;
    uint64_t _swapCycles = 0;
    uint64_t _overflows = 0;
};
