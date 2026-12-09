#include "debugger/ttd/ttdwatches.h"

#include <cstdio>
#include <set>

#include "debugger/ttd/engine/ttdbytes.h"

namespace ttd
{
namespace
{
constexpr uint8_t kWatchesVersion = 1;
constexpr uint8_t kWatchSigned = 1;
}  // namespace

bool TTDWatch::operator==(const TTDWatch& other) const
{
    return name == other.name && space == other.space && address == other.address && page == other.page &&
           size == other.size && isSigned == other.isSigned && format == other.format && view == other.view;
}

std::string TTDWatch::SeriesRange() const
{
    char at[16];
    std::snprintf(at, sizeof(at), "0x%X", static_cast<unsigned>(address));
    return space + (page >= 0 ? std::to_string(page) : std::string()) + ":" + at + ":" + std::to_string(size);
}

const char* TTDWatchFormatName(TTDWatchFormat format)
{
    switch (format)
    {
        case TTDWatchFormat::Hex:
            return "hex";
        case TTDWatchFormat::Bin:
            return "bin";
        default:
            return "dec";
    }
}

const char* TTDWatchViewName(TTDWatchView view)
{
    return view == TTDWatchView::Graph ? "graph" : "values";
}

bool ParseTTDWatchFormat(const std::string& text, TTDWatchFormat& out)
{
    if (text == "dec" || text == "decimal")
        out = TTDWatchFormat::Dec;
    else if (text == "hex")
        out = TTDWatchFormat::Hex;
    else if (text == "bin" || text == "binary")
        out = TTDWatchFormat::Bin;
    else
        return false;
    return true;
}

bool ParseTTDWatchView(const std::string& text, TTDWatchView& out)
{
    if (text == "values")
        out = TTDWatchView::Values;
    else if (text == "graph")
        out = TTDWatchView::Graph;
    else
        return false;
    return true;
}

std::string ValidateTTDWatch(const TTDWatch& watch)
{
    if (watch.name.empty() || watch.name.size() > kTTDWatchNameMax)
        return "a watch's name is 1.." + std::to_string(kTTDWatchNameMax) + " bytes";
    for (unsigned char c : watch.name)
        if (c < 0x20 || c == 0x7F)
            return "a watch's name has no control characters";
    if (watch.size != 1 && watch.size != 2)
        return "watch '" + watch.name + "': size is 1 (a byte) or 2 (a word)";
    if (watch.space.empty())
        return "watch '" + watch.name + "': space is cpu or a memory's name (ram, rom, ...)";
    for (char c : watch.space)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return "watch '" + watch.name + "': space '" + watch.space +
                   "' is cpu or a memory's name in lower case (ram, rom, ...); its page goes in page";
    if (watch.space == "cpu")
    {
        if (watch.page >= 0)
            return "watch '" + watch.name + "': space cpu takes no page (the paging of each moment applies)";
        if (watch.address + watch.size > 0x10000u)
            return "watch '" + watch.name + "': a Z80 address is 0..0xFFFF (the word's second byte too)";
    }
    else
    {
        if (watch.page < -1 || watch.page > 255)
            return "watch '" + watch.name + "': page is 0..255 (or none)";
        if (watch.address > 0xFFFFFFu)
            return "watch '" + watch.name + "': the offset is at most 0xFFFFFF";
    }
    return {};
}

std::string ValidateTTDWatches(const std::vector<TTDWatch>& list)
{
    if (list.size() > kTTDMaxWatches)
        return "at most " + std::to_string(kTTDMaxWatches) + " watches (one memory-series call reads them all)";
    std::set<std::string> names;
    for (const TTDWatch& w : list)
    {
        if (std::string why = ValidateTTDWatch(w); !why.empty())
            return why;
        if (!names.insert(w.name).second)
            return "two watches are named '" + w.name + "': names are unique";
    }
    return {};
}

std::vector<uint8_t> EncodeTTDWatches(const std::vector<TTDWatch>& list)
{
    TTDByteWriter w;
    w.U8(kWatchesVersion);
    w.Varint(list.size());
    for (const TTDWatch& watch : list)
    {
        w.Str(watch.name);
        w.Str(watch.space);
        w.Varint(watch.address);
        w.Varint(static_cast<uint64_t>(watch.page + 1));
        w.U8(watch.size);
        w.U8(watch.isSigned ? kWatchSigned : 0);
        w.U8(static_cast<uint8_t>(watch.format));
        w.U8(static_cast<uint8_t>(watch.view));
    }
    return std::move(w.bytes);
}

bool DecodeTTDWatches(const uint8_t* data, size_t size, std::vector<TTDWatch>& out)
{
    TTDByteReader r(data, size);
    uint8_t version = 0;
    uint64_t count = 0;
    if (!r.U8(version) || version != kWatchesVersion || !r.Varint(count) || count > kTTDMaxWatches)
        return false;
    std::vector<TTDWatch> list;
    for (uint64_t i = 0; i < count; ++i)
    {
        TTDWatch watch;
        uint64_t address = 0;
        uint64_t page = 0;
        uint8_t flags = 0;
        uint8_t format = 0;
        uint8_t view = 0;
        if (!r.Str(watch.name) || !r.Str(watch.space) || !r.Varint(address) || !r.Varint(page) || !r.U8(watch.size) ||
            !r.U8(flags) || !r.U8(format) || !r.U8(view) || address > 0xFFFFFFu || page > 256 || format > 2 ||
            view > 1)
            return false;
        watch.address = static_cast<uint32_t>(address);
        watch.page = static_cast<int>(page) - 1;
        watch.isSigned = (flags & kWatchSigned) != 0;
        watch.format = static_cast<TTDWatchFormat>(format);
        watch.view = static_cast<TTDWatchView>(view);
        list.push_back(std::move(watch));
    }
    if (!ValidateTTDWatches(list).empty())
        return false;
    out = std::move(list);
    return true;
}

std::optional<size_t> FindTTDWatch(const std::vector<TTDWatch>& list, const std::string& name)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].name == name)
            return i;
    return std::nullopt;
}

}  // namespace ttd
