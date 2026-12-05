/// @file ttdcontrolleractivity.cpp
/// @brief TimeTravelController::QueryActivity: memory activity as an address x time grid (TTD Studio G4,
/// docs/inprogress/2026-12-02-ttd-studio/README.md section 7.6). Every cell is the count of distinct addresses of its
/// band that its frames wrote, read or executed, from the coverage index of the active lineage: no replay, the
/// machine stays where it is.

#include "stdafx.h"

#include "timetravelcontroller.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <optional>
#include <thread>
#include <tuple>

#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

namespace ttd
{

namespace
{
/// A running machine is held this long at a time for the grid, and runs this long between (a frame is 20 ms)
constexpr std::chrono::microseconds kActivitySlice{5000};
constexpr std::chrono::microseconds kActivityGap{1000};

/// Keys of RAM pages and the ROM bucket: page fields 0..kCoverageNoPageField, 16 KB each
constexpr uint32_t kRamSpaceKeys = (kCoverageNoPageField + 1) << 14;

/// The distinct addresses a column touched: a bit per address and the list of those set, to clear only them
class DistinctSet
{
public:
    explicit DistinctSet(uint32_t size) : _bits((size + 63) / 64, 0) {}
    /// True the first time @p address is added since the last Clear
    bool Add(uint32_t address)
    {
        uint64_t& word = _bits[address >> 6];
        const uint64_t bit = uint64_t{1} << (address & 63);
        if ((word & bit) != 0)
            return false;
        word |= bit;
        _set.push_back(address);
        return true;
    }
    void Clear()
    {
        for (const uint32_t a : _set)
            _bits[a >> 6] = 0;
        _set.clear();
    }

private:
    std::vector<uint64_t> _bits;
    std::vector<uint32_t> _set;
};

/// The CPU window showing each page field in one frame (-1: none), from a checkpoint's window map
struct FrameWindows
{
    int8_t ofPage[kCoverageNoPageField + 1];
    bool valid = false;
};

void MapWindows(Memory& memory, const TTDCpuWindows& windows, FrameWindows& out)
{
    std::fill(std::begin(out.ofPage), std::end(out.ofPage), int8_t{-1});
    out.valid = windows.valid;
    if (!windows.valid)
        return;
    // A page shown in two windows goes to the lower one: a key names the byte, not the address it was reached by
    for (int w = 3; w >= 0; --w)
    {
        const MemoryPageDescriptor page = memory.DescribeWindow(windows.mode[w], windows.offset[w]);
        if (page.mode == BANK_RAM)
            out.ofPage[page.page] = static_cast<int8_t>(w);
        else if (page.mode == BANK_ROM || page.mode == BANK_CACHE)
            out.ofPage[kCoverageNoPageField] = static_cast<int8_t>(w);
    }
}
}  // namespace

TTDActivityResult TimeTravelController::QueryActivity(const TTDActivityQuery& query) const
{
    const auto started = std::chrono::steady_clock::now();
    std::optional<SessionOperation> op;
    op.emplace(*this, SessionOperation::Kind::Read);
    TTDActivityResult result;
    const ControllerLine& tip = *_lines[_tip];
    if (_lines.front()->timeline.empty() || tip.timeline.empty())
    {
        result.error = "no recorded history";
        return result;
    }

    // A play comes first (owner, 2026-12-05): a machine that runs (not paused) is held kActivitySlice at a time and runs
    // kActivityGap between, so a long grid never stops it for more than a moment. What the query reads changes only
    // with the session (the coverage index grows only while recording, which the hold parks): the same branch, lines,
    // table and history ends after a gap mean the same data, else the answer is refused and asked again
    using Clock = std::chrono::steady_clock;
    const auto signature = [this] {
        return std::make_tuple(_tip, _lines.size(), _lines[_tip]->timeline.size(), _branches.Revision(),
                               _lines.front()->timeline.empty() ? 0 : _lines.front()->timeline.front().time.frame,
                               static_cast<int>(_state.load()));
    };
    const auto before = signature();
    Emulator* emulator = _context ? _context->pEmulator : nullptr;
    auto sliceStart = Clock::now();
    // False once the session changed during a gap
    const auto yield = [&]() {
        const auto now = Clock::now();
        if (now - sliceStart < kActivitySlice)
            return true;
        // A paused machine runs nothing between slices: the whole grid in one go
        if (emulator == nullptr || !emulator->IsRunning() || emulator->IsPaused() || OnMachineThread())
        {
            sliceStart = now;
            return true;
        }
        op.reset();
        std::this_thread::sleep_for(kActivityGap);
        op.emplace(*this, SessionOperation::Kind::Read);
        sliceStart = Clock::now();
        return signature() == before;
    };
    const auto refuse = [&]() {
        TTDActivityResult refused;
        refused.error = "the history changed during the query: ask again";
        return refused;
    };
    const uint64_t end = tip.timeline.back().time.frame;
    result.fromFrame = std::min(query.fromFrame, end);
    result.toFrame = std::clamp(query.toFrame, result.fromFrame, end);

    // The kinds asked that the index covers somewhere in the range, and the frames it covers
    for (int k = 0; k < 3; ++k)
    {
        uint64_t first = 0, last = 0;
        if ((query.kinds & (1u << k)) == 0 || !LineageCoveredRange(static_cast<TTDCoverageKind>(k), first, last))
            continue;
        first = std::max(first, result.fromFrame);
        last = std::min(last, result.toFrame);
        if (first > last)
            continue;
        result.kinds |= static_cast<uint8_t>(1u << k);
        result.coveredFrom = result.covered ? std::min(result.coveredFrom, first) : first;
        result.coveredTo = result.covered ? std::max(result.coveredTo, last) : last;
        result.covered = true;
    }

    const uint64_t frames = result.toFrame - result.fromFrame + 1;
    const uint32_t columns = std::clamp<uint32_t>(query.columns, 1, TTDActivityQuery::kMaxColumns);
    result.bucketSize = (frames + columns - 1) / columns;
    result.columnCount = static_cast<size_t>((frames + result.bucketSize - 1) / result.bucketSize);

    Memory* memory = _context ? _context->pMemory : nullptr;
    auto mappedAt = [&](uint64_t frame) {
        const TTDCheckpoint* cp = LineageCheckpointAtFrame(frame);
        return cp != nullptr && cp->cpuWindows.valid;
    };
    result.space = query.space;
    if (result.space == TTDActivitySpace::Auto)
        result.space = memory != nullptr && (mappedAt(result.fromFrame) || mappedAt(result.toFrame))
                           ? TTDActivitySpace::Cpu
                           : TTDActivitySpace::Ram;
    if (result.space == TTDActivitySpace::Cpu && memory == nullptr)
    {
        result.error = "no memory to map the CPU's windows";
        return result;
    }

    const size_t cols = result.columnCount;
    if (result.space == TTDActivitySpace::Cpu)
    {
        // Bands over 64 KB: a power of two of them, so a band never straddles a window
        const uint32_t rows = std::bit_floor(std::clamp<uint32_t>(query.rows, 1, TTDActivityQuery::kMaxRows));
        const uint32_t band = std::max<uint32_t>(0x10000 / rows, 1);
        for (uint32_t r = 0; r < std::min<uint32_t>(rows, 0x10000); ++r)
            result.rows.push_back({0, r * band, r * band + band - 1});
        const unsigned bandShift = static_cast<unsigned>(std::countr_zero(band));
        DistinctSet seen(0x10000);
        std::vector<TTDCoverageKey> keys;
        FrameWindows windows;
        for (int k = 0; k < 3; ++k)
        {
            if ((result.kinds & (1u << k)) == 0)
                continue;
            std::vector<uint32_t>& cells = result.cells[k];
            cells.assign(result.rows.size() * cols, 0);
            for (size_t c = 0; c < cols; ++c)
            {
                const uint64_t from = result.fromFrame + c * result.bucketSize;
                const uint64_t to = std::min(from + result.bucketSize - 1, result.toFrame);
                for (uint64_t f = from; f <= to; ++f)
                {
                    if (!yield())
                        return refuse();
                    if (!CoverageOfFrame(f).GetFrameKeys(static_cast<TTDCoverageKind>(k), f, keys))
                        continue;
                    const TTDCheckpoint* cp = LineageCheckpointAtFrame(f);
                    MapWindows(*memory, cp ? cp->cpuWindows : TTDCpuWindows{}, windows);
                    if (!windows.valid)
                    {
                        if (k == std::countr_zero(static_cast<unsigned>(result.kinds)))
                            ++result.unmappedFrames;  // counted once, by the first kind answered
                        continue;
                    }
                    for (const TTDCoverageKey key : keys)
                    {
                        const uint32_t field = key >> 14;
                        if (field > kCoverageNoPageField || windows.ofPage[field] < 0)
                            continue;  // another memory space, or a page no window showed at the frame's start
                        const uint32_t address = static_cast<uint32_t>(windows.ofPage[field]) * 0x4000 + (key & 0x3FFF);
                        if (seen.Add(address))
                            ++cells[(address >> bandShift) * cols + c];
                    }
                }
                seen.Clear();
            }
        }
    }
    else
    {
        // Per page touched, rowsPerPage bands; the cells of a page are allocated when it is first seen
        const uint32_t rowsPerPage = std::bit_floor(
            std::clamp<uint32_t>(query.pageRows, 1, std::min<uint32_t>(TTDActivityQuery::kMaxRows, 0x4000)));
        const unsigned bandShift = static_cast<unsigned>(std::countr_zero(0x4000 / rowsPerPage));
        // Indexed by the page field (a lookup per key: a map there cost a third of the query)
        std::vector<std::array<std::vector<uint32_t>, 3>> pages(kCoverageNoPageField + 1);
        DistinctSet seen(kRamSpaceKeys);
        std::vector<TTDCoverageKey> keys;
        for (int k = 0; k < 3; ++k)
        {
            if ((result.kinds & (1u << k)) == 0)
                continue;
            for (size_t c = 0; c < cols; ++c)
            {
                const uint64_t from = result.fromFrame + c * result.bucketSize;
                const uint64_t to = std::min(from + result.bucketSize - 1, result.toFrame);
                for (uint64_t f = from; f <= to; ++f)
                {
                    if (!yield())
                        return refuse();
                    if (!CoverageOfFrame(f).GetFrameKeys(static_cast<TTDCoverageKind>(k), f, keys))
                        continue;
                    for (const TTDCoverageKey key : keys)
                    {
                        if ((key >> 14) > kCoverageNoPageField || !seen.Add(key))
                            continue;  // another memory space (VRAM and the like), or seen in this column
                        std::vector<uint32_t>& cells = pages[key >> 14][k];
                        if (cells.empty())
                            cells.assign(size_t{rowsPerPage} * cols, 0);
                        ++cells[((key & 0x3FFF) >> bandShift) * cols + c];
                    }
                }
                seen.Clear();
            }
        }
        // RAM pages in order, the ROM bucket last (its field is the largest)
        for (uint32_t field = 0; field < pages.size(); ++field)
        {
            auto& perKind = pages[field];
            if (std::all_of(perKind.begin(), perKind.end(), [](const auto& cells) { return cells.empty(); }))
                continue;  // a page nothing touched has no rows
            for (uint32_t r = 0; r < rowsPerPage; ++r)
                result.rows.push_back({field, r << bandShift, ((r + 1) << bandShift) - 1});
            for (int k = 0; k < 3; ++k)
            {
                if ((result.kinds & (1u << k)) == 0)
                    continue;
                if (perKind[k].empty())
                    perKind[k].assign(size_t{rowsPerPage} * cols, 0);
                result.cells[k].insert(result.cells[k].end(), perKind[k].begin(), perKind[k].end());
            }
        }
    }
    for (int k = 0; k < 3; ++k)
        for (const uint32_t n : result.cells[k])
            result.max[k] = std::max(result.max[k], n);
    result.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return result;
}

}  // namespace ttd
