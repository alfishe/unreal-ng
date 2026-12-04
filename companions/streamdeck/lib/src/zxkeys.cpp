#include "sdb/zxkeys.h"

#include <array>

namespace sdb::zx
{

namespace
{
// The columns of zxkeys_table.inc
enum Column
{
    kK,
    kL,
    kC,
    kKCaps,
    kLCaps,
    kSym,
    kE,
    kECaps,
    kESym,
    kG,
    kGShift,
    kColumns
};

struct Row
{
    std::string_view key;
    std::array<std::string_view, kColumns> text;
};

constexpr Row kRows[] = {
#include "zxkeys_table.inc"
};

const Row* Find(std::string_view key)
{
    for (const Row& r : kRows)
        if (r.key == key)
            return &r;
    return nullptr;
}
}  // namespace

std::optional<Cursor> ParseCursor(std::string_view s)
{
    if (s == "K")
        return Cursor::K;
    if (s == "L")
        return Cursor::L;
    if (s == "C")
        return Cursor::C;
    if (s == "E")
        return Cursor::E;
    if (s == "G")
        return Cursor::G;
    return std::nullopt;
}

bool IsKey(std::string_view key)
{
    return Find(key) != nullptr;
}

std::string Label(std::string_view key, Cursor mode, bool caps, bool sym)
{
    const Row* r = Find(key);
    if (!r)
        return {};
    if (caps && sym)
    {
        // CAPS + SYMBOL is the extended mode's key: the next key enters what E gives (in E it goes back to L)
        if (mode == Cursor::G)
            return std::string(r->text[kG]);
        mode = mode == Cursor::E ? Cursor::L : Cursor::E;
        caps = sym = false;
    }
    Column c = kL;
    switch (mode)
    {
        case Cursor::K: c = sym ? kSym : caps ? kKCaps : kK; break;
        case Cursor::L: c = sym ? kSym : caps ? kLCaps : kL; break;
        case Cursor::C: c = sym ? kSym : caps ? kLCaps : kC; break;
        case Cursor::E: c = sym ? kESym : caps ? kECaps : kE; break;
        case Cursor::G: c = caps || sym ? kGShift : kG; break;
    }
    return std::string(r->text[c]);
}

}  // namespace sdb::zx
