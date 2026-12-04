#pragma once

// What a ZX Spectrum key enters now: the 48K ROM's keyword, letter, symbol or editing code for the cursor mode the
// machine's editor is in (K, L, C, E, G: the core's readout input.zx_cursor) and the shifts the deck holds (a latched
// strip zone, a held key or dial). A key face with `zx` (scenario.h Face::zx) shows it as its label. The table comes
// from the ROM's own key tables (companions/streamdeck/tools/gen_zxkeys.py writes src/zxkeys_table.inc).

#include <optional>
#include <string>
#include <string_view>

namespace sdb::zx
{

enum class Cursor
{
    K,  // keyword: a letter key enters its keyword (PRINT on P)
    L,  // letters, lower case
    C,  // capitals (CAPS LOCK)
    E,  // extended: the green words above the keys, a shift the red ones below
    G   // graphics: the block graphics on the digits, the UDGs on the letters
};

// The readout the cursor comes from: {mode: "K" | "L" | "C" | "E" | "G" | null} (null: the 48K editor is not running)
inline constexpr std::string_view kCursorReadout = "input.zx_cursor";

// "K" .. "G"; nullopt for anything else
[[nodiscard]] std::optional<Cursor> ParseCursor(std::string_view s);

// One of the 40 keys by the name input.key takes: "1".."0", "a".."z", "enter", "space", "caps", "symbol"
[[nodiscard]] bool IsKey(std::string_view key);

// What `key` enters with the cursor in `mode` and CAPS SHIFT / SYMBOL SHIFT held. Both shifts at once are the
// extended mode's key (the label is what the next key enters in E). "" for an unknown key. The text is upper case
// (the deck's font), the pound and copyright signs as draw.h's '\x01' and '\x02'.
[[nodiscard]] std::string Label(std::string_view key, Cursor mode, bool caps, bool sym);

}  // namespace sdb::zx
