#pragma once

/// @file evedisplaylog.h
/// @brief The display log of an FT812-compatible chip (docs/emulator/analysis/display-log.md): each display list swap
/// as it is asked for and as it is applied, with the machine's time and, for a swap the Z80 asked for, its PC. The
/// card fills it from the chip's swap observer (EveSetSwapObserver) while the log is on; the automation surfaces read
/// it through displaylogcontrol.h.
///
/// What a game's jerks come from: a list held for more FT812 frames than its neighbors (the game was late), a swap
/// that changed nothing (the same list asked for again), a line swap landing inside the visible lines (two lists in
/// one picture). The log keeps the last `capacity` events and the totals of all of them, and the words of each list an
/// apply showed, once per distinct list (by content hash) while an event in the ring refers to it: the list shown in
/// FT812 frame N decodes later as the shown one does now.
///
/// Thread: Record runs on the thread that advances the chip (the emulation thread, the VDAC4's ESP worker); the reads
/// run on any thread. A mutex guards both (a few events per FT812 frame).

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "debugger/shadowcallstack.h"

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
        Hazard = 2,     ///< a frame whose drawing read RAM_G blocks the host or the coprocessor wrote in it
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

    /// RAM_G hazards: 256-byte blocks (EVE_RAMG_BLOCK_BYTES); an event names the first kHazardWriters host writes
    /// into a hazard block
    static constexpr uint32_t kRamGBlockBytes = 256;
    static constexpr size_t kHazardWriters = 4;
    /// A Z80 PC's callers kept (the innermost open calls): a host request's and a RAM_G write's PC is often a shared
    /// SPI routine
    static constexpr size_t kCallers = 3;

    /// A host write into RAM_G over SPI (one chip select's data), as the card saw it
    struct RamGWrite
    {
        uint32_t address = 0;  ///< RAM_G byte address of the first data byte
        uint32_t length = 0;   ///< data bytes
        uint16_t pc = 0;
        uint32_t page = 0;
        bool pcKnown = false;  ///< the Z80's (not the VDAC4 ESP's)
        bool dma = false;      ///< an SPI DMA was running: the bytes are the DMA's, the PC only where the CPU was
        uint8_t callerCount = 0;  ///< the callers known (calls open before the log started are not)
        std::array<CodeCaller, kCallers> callers{};  ///< innermost first: who called the PC's routine
    };

    static constexpr size_t kDefaultCapacity = 4096;
    static constexpr size_t kMaxCapacity = 1 << 20;
    static constexpr size_t kDlWords = 2048;  ///< RAM_DL: 8 KB
    /// The kept lists' words at most (a full RAM_DL is 8 KB); past it a new list is not kept (`listsNotKept`)
    static constexpr size_t kMaxKeptBytes = size_t{256} << 20;

    /// A list's words as an apply showed them: RAM_DL from word 0, the trailing zero words (DISPLAY) cut, and the
    /// REG_MACRO_0 / 1 its MACRO words run
    struct KeptList
    {
        uint64_t id = 0;               ///< content hash of words and macros, never 0
        std::vector<uint32_t> words;
        uint32_t macro0 = 0;
        uint32_t macro1 = 0;
    };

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
        uint8_t callerCount = 0;   ///< pcKnown: the callers known (calls open before the log started are not)
        std::array<CodeCaller, kCallers> callers{};  ///< innermost first: who called the PC's routine
        int64_t held = -1;         ///< applied, changed: FT812 frames the list before was shown; -1 = the first
        int64_t latencyClocks = -1;///< applied: chip clocks since its request; -1 = no request seen
        uint64_t listId = 0;       ///< applied: the kept list it showed (KeptList::id); 0 = not kept
        /// hazard: blocks the frame's drawing read and the host / the coprocessor wrote in the same frame, the
        /// blocks read and written, the first hazard block's address, and the host writes into hazard blocks
        uint32_t hostHazards = 0;
        uint32_t coproHazards = 0;
        uint32_t readBlocks = 0;
        uint32_t hostWriteBlocks = 0;
        uint32_t coproWriteBlocks = 0;
        uint32_t firstHazard = 0;
        uint32_t writerCount = 0;  ///< host writes that touched a hazard block (the first kHazardWriters kept)
        std::array<RamGWrite, kHazardWriters> writers{};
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
        uint64_t listsKept = 0;     ///< distinct lists kept now (referred to by events in the ring)
        uint64_t listBytes = 0;     ///< their words' bytes
        uint64_t listsNotKept = 0;  ///< applies whose list was not kept (kMaxKeptBytes reached)
        bool hazardsOn = false;     ///< the RAM_G hazard check runs (start hazards=true)
        uint64_t framesChecked = 0; ///< frames whose RAM_G access was read
        uint64_t framesUnknown = 0; ///< of them not drawn: the reads unknown (writes still counted)
        uint64_t hazardFrames = 0;  ///< frames with a hazard
        uint64_t hostHazardBlocks = 0;
        uint64_t coproHazardBlocks = 0;
    };

    /// A kept list and the apply that showed it
    struct ListAt
    {
        uint64_t seq = 0;        ///< the applied event
        uint64_t shownFrom = 0;  ///< the first FT812 frame (REG_FRAMES) it was shown in
        Entry entry;
        KeptList list;
    };

    struct Snapshot
    {
        bool on = false;
        size_t capacity = 0;
        Totals totals;
        std::vector<Entry> entries;  ///< oldest first, at most the `last` asked for
    };

    /// Start (or restart) with an empty ring of `capacity` events; `hazards`: the RAM_G hazard check counts too
    void Start(size_t capacity, bool hazards = false);
    /// A frame's RAM_G access was read: `drawn` false = its reads are unknown. A hazard is recorded as an event
    void CountHazardFrame(bool drawn);
    /// Stop recording; what was recorded stays readable
    void Stop();
    /// Forget the events and the totals (stays on or off)
    void Clear();
    bool IsOn() const;

    /// One event, its derived fields (held, latency, listId; midFrame given) filled here; nothing while off. An
    /// apply passes the words it showed (RAM_DL, any length: the trailing zero words are cut here) and REG_MACRO_0 / 1
    void Record(Entry entry, const uint32_t* words = nullptr, size_t count = 0, uint32_t macro0 = 0,
                uint32_t macro1 = 0);

    /// The list event `seq` left shown: that of the newest apply at or before it with its list kept
    std::optional<ListAt> ListOfEvent(uint64_t seq) const;
    /// The list shown in FT812 frame `frame` (REG_FRAMES): the newest apply shown from that frame or before it
    /// (a line swap inside the frame shows its list in the lines below)
    std::optional<ListAt> ListOfFrame(uint64_t frame) const;

    /// The first FT812 frame an apply's list is shown in: a frame swap's is the next one (its chipFrame is before
    /// the frame's increment), a line swap's the one being scanned
    static uint64_t ShownFrom(const Entry& entry);

    /// The state and the newest `last` events
    Snapshot GetSnapshot(size_t last) const;

private:
    void ResetLocked();
    uint64_t KeepLocked(const uint32_t* words, size_t count, uint32_t macro0, uint32_t macro1);
    void ReleaseLocked(uint64_t id);
    std::optional<ListAt> ListAtLocked(const Entry& entry) const;

    struct Kept
    {
        KeptList list;
        size_t refs = 0;  ///< events in the ring that refer to it
    };

    mutable std::mutex _mutex;
    bool _on = false;
    bool _hazards = false;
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
    std::unordered_map<uint64_t, Kept> _kept;
};
