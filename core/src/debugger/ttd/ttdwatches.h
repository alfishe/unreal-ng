#pragma once

/// @file ttdwatches.h
/// @brief The session's watch list (TTD Studio G5, docs/inprogress/2026-12-02-ttd-studio/README.md §7.4, §8): the
/// memory variables a person or an agent follows over the history (lives, a score, a state byte), at most 16, in
/// their order. Session metadata like the branch names: kept with the recording (appended next to it at each edit,
/// written into a saved .ttd, read back by a load), never part of the recorded machine.
///
/// An entry names a byte or a word: space "cpu" (a Z80 address, through the paging of each moment) or a memory's
/// name ("ram", "rom", a device's), then for a paged memory its page (ram7) and the offset in the page. The other
/// fields say how to show it: signed, decimal / hex / binary, the values (a logic analyzer's bus view) or a graph.
/// memory-series reads it: the range "<space><page>:<address>:<size>" (cpu: "cpu:0x5C3A:1").
///
/// Worked example: add "lives" at 0x5C3A (cpu, a byte, decimal, values), add "score" at ram7 0x1800 (a word, hex);
/// move "score" to 0: the list is score, lives; its record is version 1, count 2, then each entry's fields.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ttd
{

/// At most this many watches: one memory-series call reads them all (its range limit)
constexpr size_t kTTDMaxWatches = 16;
/// A watch's name: 1..64 bytes, unique in the list
constexpr size_t kTTDWatchNameMax = 64;

enum class TTDWatchFormat : uint8_t
{
    Dec = 0,
    Hex = 1,
    Bin = 2
};

enum class TTDWatchView : uint8_t
{
    Values = 0,   ///< a segment per run of one value, the value written inside, a slanted edge at each change
    Graph = 1     ///< a step line scaled to the value's range
};

struct TTDWatch
{
    std::string name;
    std::string space = "cpu";   ///< "cpu" or a memory's name (lower case)
    uint32_t address = 0;        ///< cpu: the Z80 address; a memory: the offset (in the page when page >= 0)
    int page = -1;               ///< a paged memory's page (ram7); -1: none (cpu, or the memory as a whole)
    uint8_t size = 1;            ///< 1 (a byte) or 2 (a little-endian word)
    bool isSigned = false;
    TTDWatchFormat format = TTDWatchFormat::Dec;
    TTDWatchView view = TTDWatchView::Values;

    bool operator==(const TTDWatch& other) const;
    bool operator!=(const TTDWatch& other) const { return !(*this == other); }
    /// The memory-series range: "cpu:0x5C3A:1", "ram7:0x1800:2"
    std::string SeriesRange() const;
};

const char* TTDWatchFormatName(TTDWatchFormat format);
const char* TTDWatchViewName(TTDWatchView view);
bool ParseTTDWatchFormat(const std::string& text, TTDWatchFormat& out);
bool ParseTTDWatchView(const std::string& text, TTDWatchView& out);

/// Empty when @p watch can be kept; otherwise one sentence saying what is wrong with it
std::string ValidateTTDWatch(const TTDWatch& watch);
/// Empty when @p list can be kept (each entry valid, names unique, at most kTTDMaxWatches)
std::string ValidateTTDWatches(const std::vector<TTDWatch>& list);

/// The list's bytes (version 1): the holder stream of a saved session and the body of its meta record
std::vector<uint8_t> EncodeTTDWatches(const std::vector<TTDWatch>& list);
/// False for damaged bytes or a later version: the caller keeps what it had
bool DecodeTTDWatches(const uint8_t* data, size_t size, std::vector<TTDWatch>& out);

/// The index of the watch named @p name, or nullopt
std::optional<size_t> FindTTDWatch(const std::vector<TTDWatch>& list, const std::string& name);

}  // namespace ttd
