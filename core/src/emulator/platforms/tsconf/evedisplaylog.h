#pragma once

/// @file evedisplaylog.h
/// @brief The display log of an FT812-compatible chip (docs/emulator/analysis/display-log.md): each display list swap
/// as it is asked for and as it is applied, with the machine's time and, for a swap the Z80 asked for, its PC. The
/// card fills it from the chip's swap observer (EveSetSwapObserver) while the log is on; the automation surfaces read
/// it through displaylogcontrol.h.
///
/// What a game's jerks come from: a list held for more FT812 frames than its neighbors (the game was late), a swap
/// that changed nothing (the same list asked for again), a line swap landing inside the visible lines (two lists in
/// one picture). The log keeps the last `capacity` events and the totals of all of them.
///
/// Thread: Record runs on the thread that advances the chip (the emulation thread, the VDAC4's ESP worker); the reads
/// run on any thread. A mutex guards both (a few events per FT812 frame).

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

/// One word of a display list as the chip's drawing walks it (EveWalkDisplayList's EveDlStep, without eve.h here): the
/// state the word leaves
struct EveDisplayListStep
{
    uint32_t index = 0;         ///< RAM_DL word index
    uint32_t word = 0;          ///< the word executed (a MACRO: the REG_MACRO word it ran, fromMacro)
    uint8_t depth = 0;          ///< call depth after the word
    bool fromMacro = false;
    uint8_t primitive = 0;      ///< BEGIN in effect, 0 none
    bool vertex = false;        ///< VERTEX2F / VERTEX2II
    uint8_t handle = 0;         ///< a vertex: the handle it draws (VERTEX2II its own); else BITMAP_HANDLE
    uint8_t cell = 0;
    uint8_t vertexFormat = 0;
    uint8_t format = 0;         ///< the handle's BITMAP_LAYOUT format
    int32_t x = 0;              ///< a vertex: its position in 1/16 pixel, format and translate applied
    int32_t y = 0;
    int32_t translateX = 0;     ///< VERTEX_TRANSLATE_X / Y, 1/16 pixel
    int32_t translateY = 0;
    int32_t transform[6] = {};  ///< BITMAP_TRANSFORM_A..F (A, B, D, E 8.8; C, F 15.8)
    uint32_t source = 0;        ///< the handle's BITMAP_SOURCE
    uint32_t stride = 0;
    uint32_t layoutHeight = 0;
    uint32_t width = 0;         ///< BITMAP_SIZE(_H), 0 read as 2048
    uint32_t height = 0;
};

/// A display list walked from word 0 to where the drawing stops
struct EveDisplayListWalk
{
    enum class End : uint8_t
    {
        Display = 0,       ///< DISPLAY
        EndOfList = 1,     ///< ran off the end of RAM_DL
        CallOverflow = 2,  ///< CALL with the call stack full
        ReturnAtTop = 3,   ///< RETURN at depth 0
        CommandLimit = 4,  ///< the per-line command limit
        Truncated = 5,     ///< `max` steps kept, the walk stopped there
    };
    End end = End::Display;
    std::vector<EveDisplayListStep> steps;
};

class EveDisplayLog
{
public:
    enum class Kind : uint8_t
    {
        Requested = 0,  ///< REG_DLSWAP written with DLSWAP_LINE or DLSWAP_FRAME
        Applied = 1,    ///< the pending list became the shown one
    };

    enum class Source : uint8_t
    {
        Host = 0,         ///< a host write of REG_DLSWAP (the Z80 over SPI; on the VDAC4 the ESP)
        Coprocessor = 1,  ///< CMD_SWAP, or a command that swaps itself
        State = 2,        ///< a swap pending in a state loaded (snapshot, TTD seek)
        Count = 3,
    };

    static constexpr uint8_t kModeLine = 1;   ///< DLSWAP_LINE
    static constexpr uint8_t kModeFrame = 2;  ///< DLSWAP_FRAME

    /// The hold histogram's buckets: 1, 2, ..., kHoldBuckets - 1 frames, and kHoldBuckets or more
    static constexpr size_t kHoldBuckets = 8;

    static constexpr size_t kDefaultCapacity = 4096;
    static constexpr size_t kMaxCapacity = 1 << 20;

    struct Entry
    {
        uint64_t seq = 0;          ///< 1, 2, ... since the start (or the last clear)
        Kind kind = Kind::Requested;
        Source source = Source::Host;
        uint8_t mode = 0;          ///< kModeLine, kModeFrame
        bool changed = false;      ///< applied: the shown list's words differ from the ones shown before
        bool unscanned = false;    ///< applied at once, with no picture being scanned
        bool midFrame = false;     ///< applied by a line swap inside the visible lines: two lists in one picture
        bool pcKnown = false;      ///< pc / page hold the Z80 instruction that asked (a host request by the Z80)
        uint32_t line = 0;         ///< the chip's scan line (a line swap: the line at whose end)
        uint64_t clock = 0;        ///< the chip's clock (EveTotalClocks)
        uint64_t chipFrame = 0;    ///< REG_FRAMES (a frame swap: before the frame's increment)
        uint64_t list = 0;         ///< the shown list's version after the event (same version, same words)
        uint64_t machineFrame = 0; ///< the machine's frame (EmulatorState::frame_counter)
        uint32_t frameTact = 0;    ///< raster tact in that frame (3.5 MHz)
        uint32_t hz = 0;           ///< the chip's system clock at the event (0: stopped)
        uint16_t pc = 0;
        uint32_t page = 0;         ///< physical page of the PC (Memory::ExecPhysOffset >> 14)
        int64_t held = -1;         ///< applied, changed: FT812 frames the list before was shown; -1 = the first
        int64_t latencyClocks = -1;///< applied: chip clocks since its request; -1 = no request seen
    };

    struct Totals
    {
        std::array<uint64_t, static_cast<size_t>(Source::Count)> requested{};
        uint64_t applied = 0;
        uint64_t changed = 0;       ///< applied with new words
        uint64_t unchanged = 0;     ///< applied with the same words: a swap that showed nothing new
        uint64_t unscanned = 0;
        uint64_t midFrame = 0;
        uint64_t lineSwaps = 0;     ///< applied by DLSWAP_LINE
        uint64_t frameSwaps = 0;    ///< applied by DLSWAP_FRAME
        std::array<uint64_t, kHoldBuckets> hold{};  ///< changed applies by the frames the list before was held
        uint64_t holdSum = 0;       ///< frames, over the changed applies with a hold
        uint64_t holdCount = 0;
        uint64_t holdMax = 0;
        uint64_t holdMaxSeq = 0;    ///< the entry that ended the longest hold
        uint64_t latencyCount = 0;  ///< applies with their request seen
        uint64_t latencySum = 0;    ///< chip clocks
        uint64_t latencyMax = 0;
        uint32_t hz = 0;            ///< the chip's system clock at the last apply (latencies in time)
        uint64_t events = 0;        ///< all recorded
        uint64_t dropped = 0;       ///< overwritten in the ring (the totals still count them)
    };

    struct Snapshot
    {
        bool on = false;
        size_t capacity = 0;
        Totals totals;
        std::vector<Entry> entries;  ///< oldest first, at most the `last` asked for
    };

    /// Start (or restart) with an empty ring of `capacity` events
    void Start(size_t capacity);
    /// Stop recording; what was recorded stays readable
    void Stop();
    /// Forget the events and the totals (stays on or off)
    void Clear();
    bool IsOn() const;

    /// One event, its derived fields (held, latency, midFrame given) filled here; nothing while off
    void Record(Entry entry);

    /// The state and the newest `last` events
    Snapshot GetSnapshot(size_t last) const;

private:
    void ResetLocked();

    mutable std::mutex _mutex;
    bool _on = false;
    size_t _capacity = kDefaultCapacity;
    std::vector<Entry> _ring;
    size_t _next = 0;  ///< where the next event goes
    size_t _count = 0; ///< events in the ring
    Totals _totals;
    uint64_t _seq = 0;
    bool _haveChangedApply = false;
    uint64_t _lastChangedFrame = 0;  ///< the first FT812 frame the last changed list was shown in
    bool _requestPending = false;
    uint64_t _requestClock = 0;      ///< the newest request not yet applied
};
