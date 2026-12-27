// eve-replay --display-log: the display list swap log of a replay (EveSetSwapObserver), one row per event, and its
// summary. The field names are those of unreal-ng's live display log (requested / applied, held, latency_clocks,
// mid_frame, unscanned), so the two can be compared.
//
// Columns (TSV, one header line):
//   record          the capture's frame record the event falls before (1-based, as --png and --scene count)
//   kind            requested | applied
//   source          host (REG_DLSWAP) | coprocessor (CMD_SWAP and the commands that swap) | state (a loaded state's)
//   mode            line | frame (DLSWAP_LINE / DLSWAP_FRAME)
//   clock           EveTotalClocks at the event (CMD_SWAP with firmware timing: its write's clock)
//   frames          REG_FRAMES at the event
//   line            the scan line (0 at the frame's first line, VCYCLE lines a frame)
//   dl_version      the shown list's version after the event
//   changed         applied: the shown words differ from the ones before (else -)
//   unscanned       applied: at once, with no picture being scanned (else -)
//   mid_frame       applied: a line swap at the end of a visible line other than the last (else -)
//   latency_clocks  applied: clocks since the first request after the swap before; - when none was seen
//   held            applied: REG_FRAMES since the swap applied before (the frames the list before was shown); - for
//                   the first
#pragma once

#include <eve/eve.h>

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

namespace EveReplay
{

class DisplayLog
{
public:
    // Rows of the records FROM..TO only (1-based; 0, 0: all). The summary counts the same rows
    void Limit(uint64_t from, uint64_t to)
    {
        from_ = from;
        to_ = to;
    }
    bool Wants(uint64_t record) const { return from_ == 0 || (record >= from_ && record <= to_); }

    // Rows go to `out` (nullptr: none, only the summary)
    void Start(FILE* out)
    {
        out_ = out;
        if (out_)
            std::fputs("record\tkind\tsource\tmode\tclock\tframes\tline\tdl_version\tchanged\tunscanned\tmid_frame\t"
                       "latency_clocks\theld\n",
                       out_);
    }

    // One event. `record`: the frame record it falls before; `timing`: the chip's timing at the event
    void Add(const EveSwapEvent& e, uint64_t record, const EveTiming& timing)
    {
        if (e.kind == EVE_SWAP_REQUESTED)
        {
            if (!requestOpen_)
            {
                requestOpen_ = true;
                requestClock_ = e.clock;
            }
            if (Wants(record))
            {
                ++requested_[e.source];
                Row(e, record, "-", "-", "-", "-", "-");
            }
            return;
        }
        const bool mid = e.mode == kModeLine && !e.unscanned && e.line >= timing.voffset &&
                         e.line + 1 < static_cast<uint32_t>(timing.voffset) + timing.vsize;
        const bool latencyKnown = requestOpen_;
        const int64_t latency = static_cast<int64_t>(e.clock) - static_cast<int64_t>(requestClock_);
        const bool heldKnown = appliedSeen_;
        const uint64_t held = e.frame - lastAppliedFrame_;
        requestOpen_ = false;
        appliedSeen_ = true;
        lastAppliedFrame_ = e.frame;
        if (!Wants(record))
            return;
        ++applied_[e.source];
        e.changed ? ++changed_ : ++same_;
        unscanned_ += e.unscanned;
        midFrame_ += mid ? 1 : 0;
        if (latencyKnown)
        {
            latencyMax_ = std::max(latencyMax_, latency);
            ++latencies_;
        }
        if (heldKnown)
        {
            ++heldCount_;
            heldSum_ += held;
            heldMin_ = std::min(heldMin_, held);
            heldMax_ = std::max(heldMax_, held);
            ++heldHistogram_[std::min<uint64_t>(held, kHeldOpenBucket)];
        }
        Row(e, record, e.changed ? "1" : "0", e.unscanned ? "1" : "0", mid ? "1" : "0",
            latencyKnown ? std::to_string(latency).c_str() : "-",
            heldKnown ? std::to_string(held).c_str() : "-");
    }

    // The summary, each line starting with "display: "
    void Summary(FILE* out) const
    {
        const char* sources[] = {"host", "coprocessor", "state"};
        std::fprintf(out, "display: %" PRIu64 " requested, %" PRIu64 " applied (%" PRIu64 " changed, %" PRIu64
                          " same, %" PRIu64 " unscanned, %" PRIu64 " mid-frame)\n",
                     Total(requested_), Total(applied_), changed_, same_, unscanned_, midFrame_);
        for (uint32_t s = 0; s < kSources; ++s)
            if (requested_[s] || applied_[s])
                std::fprintf(out, "display: %s: %" PRIu64 " requested, %" PRIu64 " applied\n", sources[s],
                             requested_[s], applied_[s]);
        if (heldCount_)
        {
            std::fprintf(out, "display: held frames: min %" PRIu64 ", avg %.2f, max %" PRIu64 " over %" PRIu64
                              " swaps\n",
                         heldMin_, static_cast<double>(heldSum_) / static_cast<double>(heldCount_), heldMax_,
                         heldCount_);
            std::fprintf(out, "display: held histogram:");
            for (const auto& [held, count] : heldHistogram_)
                std::fprintf(out, " %" PRIu64 "%s:%" PRIu64, held, held == kHeldOpenBucket ? "+" : "", count);
            std::fprintf(out, "\n");
        }
        if (latencies_)
            std::fprintf(out, "display: latency max %" PRId64 " clocks over %" PRIu64 " swaps\n", latencyMax_,
                         latencies_);
    }

    uint64_t Rows() const { return rows_; }

private:
    static constexpr uint8_t kModeLine = 1;          // DLSWAP_LINE
    static constexpr uint8_t kModeFrame = 2;         // DLSWAP_FRAME
    static constexpr uint32_t kSources = 3;          // EVE_SWAP_FROM_HOST, _COPROCESSOR, _STATE
    static constexpr uint64_t kHeldOpenBucket = 10;  // the histogram's last bucket: this many frames or more

    static uint64_t Total(const uint64_t (&counts)[kSources])
    {
        uint64_t n = 0;
        for (uint64_t c : counts)
            n += c;
        return n;
    }

    void Row(const EveSwapEvent& e, uint64_t record, const char* changed, const char* unscanned, const char* mid,
             const std::string& latency, const std::string& held)
    {
        ++rows_;
        if (!out_)
            return;
        const char* sources[] = {"host", "coprocessor", "state"};
        std::fprintf(out_,
                     "%" PRIu64 "\t%s\t%s\t%s\t%" PRIu64 "\t%" PRIu64 "\t%u\t%" PRIu64 "\t%s\t%s\t%s\t%s\t%s\n",
                     record, e.kind == EVE_SWAP_APPLIED ? "applied" : "requested",
                     e.source < kSources ? sources[e.source] : "?",
                     e.mode == kModeLine ? "line" : e.mode == kModeFrame ? "frame" : "?", e.clock, e.frame, e.line,
                     e.dlVersion, changed, unscanned, mid, latency.c_str(), held.c_str());
    }

    FILE* out_ = nullptr;
    uint64_t from_ = 0, to_ = 0;
    bool requestOpen_ = false;    // a request seen since the swap applied before
    uint64_t requestClock_ = 0;   // the first one's clock
    bool appliedSeen_ = false;
    uint64_t lastAppliedFrame_ = 0;
    uint64_t rows_ = 0;
    uint64_t requested_[kSources] = {}, applied_[kSources] = {};
    uint64_t changed_ = 0, same_ = 0, unscanned_ = 0, midFrame_ = 0;
    int64_t latencyMax_ = 0;
    uint64_t latencies_ = 0;
    uint64_t heldCount_ = 0, heldSum_ = 0, heldMin_ = UINT64_MAX, heldMax_ = 0;
    std::map<uint64_t, uint64_t> heldHistogram_;
};

} // namespace EveReplay
