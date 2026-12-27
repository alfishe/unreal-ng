// eve-replay --hazards: writes into RAM_G bytes the shown or the pending display list reads as bitmaps, from a
// replay (EveSetRamGWriteObserver), one row per write range and bitmap it hits, and a summary.
//
// A write range is a run of stores to consecutive addresses by the same writer within one frame record and with no
// swap between them; it is checked against the lists as they are at its first store. A bitmap's bytes are those of
// each BITMAPS vertex's cell in the walk of the list (EveWalkDisplayList): from source + cell * stride * layout
// height, whole rows (stride bytes) of the rows the pixels reach: BITMAP_SIZE's height (not past the layout) when the
// transform maps rows one to one, with a scale or offset on rows the rows reached plus one each side when inside the
// layout, else the whole layout (a rotation, a wrap). A vertex partly off the screen counts all its rows; the palette
// of a paletted format and a text's font are not counted.
//
// Columns (TSV, one header line):
//   record       the capture's frame record the write falls before (1-based, as --png and --display-log count)
//   clock        EveTotalClocks at the range's first store
//   source       host | coprocessor
//   from, to     the range's first and last byte (hex)
//   list         shown | pending
//   dl_index     the RAM_DL word index of the first vertex that draws the bitmap
//   handle       its bitmap handle
//   bitmap_from, bitmap_to  the bitmap's first and last byte (hex)
#pragma once

#include <eve/eve.h>

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace EveReplay
{

class HazardLog
{
public:
    struct Bitmap
    {
        uint64_t from, to; // [from, to)
        uint32_t dlIndex;
        uint8_t handle;
    };

    void Start(FILE* out)
    {
        out_ = out;
        if (out_)
            std::fputs("record\tclock\tsource\tfrom\tto\tlist\tdl_index\thandle\tbitmap_from\tbitmap_to\n", out_);
    }

    // One RAM_G store (the observer's), `record`: the frame record it falls before
    void Add(const EveChip* chip, uint32_t address, uint8_t source, uint64_t clock, uint64_t record)
    {
        if (open_ && address == end_ && source == source_ && record == record_)
        {
            ++end_;
            return;
        }
        Flush();
        open_ = true;
        from_ = address;
        end_ = uint64_t{address} + 1;
        source_ = source;
        clock_ = clock;
        record_ = record;
        Read(chip, kShown, shown_);
        Read(chip, kPending, pending_);
    }

    // The open range checked: at a frame record, a swap and the end
    void Flush()
    {
        if (!open_)
            return;
        open_ = false;
        ++ranges_[Source()];
        bool hit = false;
        const struct
        {
            const char* name;
            int list;
            const std::vector<Bitmap>& bitmaps;
        } lists[] = {{"shown", kShown, shown_}, {"pending", kPending, pending_}};
        for (const auto& l : lists)
            for (const Bitmap& b : l.bitmaps)
            {
                if (b.to <= from_ || b.from >= end_)
                    continue;
                hit = true;
                ++rows_[Source()][l.list];
                if (out_)
                    std::fprintf(out_, "%" PRIu64 "\t%" PRIu64 "\t%s\t0x%06" PRIx64 "\t0x%06" PRIx64 "\t%s\t%u\t%u\t0x%06" PRIx64
                                       "\t0x%06" PRIx64 "\n",
                                 record_, clock_, Source() == 0 ? "host" : "coprocessor", from_, end_ - 1, l.name,
                                 b.dlIndex, b.handle, b.from, b.to - 1);
            }
        hitRanges_[Source()] += hit ? 1 : 0;
    }

    // The summary, each line starting with "hazards: "
    void Summary(FILE* out) const
    {
        const char* names[] = {"host", "coprocessor"};
        for (uint32_t s = 0; s < kSources; ++s)
            std::fprintf(out, "hazards: %s: %" PRIu64 " of %" PRIu64 " write ranges hit a bitmap (%" PRIu64
                              " shown, %" PRIu64 " pending bitmap hits)\n",
                         names[s], hitRanges_[s], ranges_[s], rows_[s][kShown], rows_[s][kPending]);
    }

    uint64_t HitRanges(uint32_t source) const { return hitRanges_[source]; }

    // The bitmaps the list reads (exposed for the tests)
    static void Read(const EveChip* chip, int active, std::vector<Bitmap>& out)
    {
        out.clear();
        EveWalkDisplayList(chip, active, &OnStep, &out);
    }

private:
    static constexpr int kPending = 0, kShown = 1; // EveWalkDisplayList's `active`
    static constexpr uint32_t kSources = 2;        // EVE_RAMG_WRITE_HOST, _COPROCESSOR
    static constexpr uint8_t kBitmaps = 1;         // BEGIN(BITMAPS)
    static constexpr int32_t kOne = 256;           // 1.0 in BITMAP_TRANSFORM_A / E (8.8)
    static constexpr int kFixedShift = 8;          // 8.8 / 15.8 fixed point
    static constexpr uint32_t kTransformD = 3, kTransformE = 4, kTransformF = 5;

    // The layout rows the vertex's pixels reach: BITMAP_SIZE's height when rows map one to one (E = 1.0, D = F = 0);
    // with only a scale or an offset on rows (D = 0) the rows its first and last pixel reach, a row more each side
    // (pixel centres, BILINEAR), when they stay inside the layout; else (a rotation, a wrap) the whole layout
    static int64_t FirstRow(const EveDlStep& s) { return RowSpan(s).first; }
    static int64_t LastRow(const EveDlStep& s) { return RowSpan(s).second; }
    static std::pair<int64_t, int64_t> RowSpan(const EveDlStep& s)
    {
        const int64_t layout = s.layoutHeight;
        const int32_t* t = s.transform;
        const std::pair<int64_t, int64_t> whole{0, layout - 1};
        if (layout == 0 || t[kTransformD] != 0)
            return whole;
        const int64_t e = t[kTransformE], f = t[kTransformF], height = s.height;
        if (e == kOne && f == 0)
            return {0, std::min(height, layout) - 1};
        const int64_t top = f, bottom = f + e * height; // 8.8 texel rows at the first and past the last pixel
        const int64_t lo = std::min(top, bottom) >> kFixedShift, hi = std::max(top, bottom) >> kFixedShift;
        if (lo < 0 || hi >= layout)
            return whole;
        return {std::max<int64_t>(lo - 1, 0), std::min(hi + 1, layout - 1)};
    }

    uint32_t Source() const { return source_ == EVE_RAMG_WRITE_COPROCESSOR ? 1 : 0; }

    static int OnStep(void* user, const EveDlStep* s)
    {
        if (!s->vertex || s->primitive != kBitmaps)
            return 0;
        const int64_t first = FirstRow(*s), last = LastRow(*s);
        const uint64_t cell = uint64_t{s->source} + uint64_t{s->cell} * s->stride * s->layoutHeight;
        const Bitmap b{cell + uint64_t(first) * s->stride, cell + uint64_t(last + 1) * s->stride, s->index, s->handle};
        auto& out = *static_cast<std::vector<Bitmap>*>(user);
        if (b.to > b.from && std::none_of(out.begin(), out.end(),
                                          [&](const Bitmap& o) { return o.from == b.from && o.to == b.to; }))
            out.push_back(b);
        return 0;
    }

    FILE* out_ = nullptr;
    bool open_ = false;
    uint64_t from_ = 0, end_ = 0, clock_ = 0, record_ = 0;
    uint8_t source_ = 0;
    std::vector<Bitmap> shown_, pending_;
    uint64_t ranges_[kSources] = {}, hitRanges_[kSources] = {}, rows_[kSources][2] = {};
};

} // namespace EveReplay
