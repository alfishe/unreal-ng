#pragma once

/// @file disassemblysource.h
/// @brief The source column of the disassembly (Debug > Metadata > Source Lines;
/// docs/inprogress/2026-09-21-devtools-roadmap/phase1-debuginfo-plan.md §3.4): for each row from the top down, the
/// source line of loaded debug info at its address, shown where a source line starts; a row whose bytes in memory are
/// not the build's is stale. Reads ListingParser::SourceInfoAt (copied under its lock, never waiting), so the GUI
/// thread may call it while another thread loads a listing.

#include <QString>
#include <cstdint>

class ListingParser;

/// What a disassembly row shows of the source
struct DisassemblySourceCell
{
    bool found = false;  ///< a source line covers the row
    QString pos;         ///< "file:line" where a source line starts ("" on further rows of the same line)
    QString text;        ///< that line's source text
    bool stale = false;  ///< the bytes in memory are not the build's
};

class DisassemblySourceColumn
{
public:
    /// `listing` null or not loaded: every cell empty
    explicit DisassemblySourceColumn(const ListingParser* listing);

    /// The next row (rows in order, top down)
    DisassemblySourceCell Row(uint16_t address);

    /// A row's tooltip: its source line in the middle, highlighted, the lines around it, page, macro line, why stale
    /// (rich text, sourcetip.h; "" without a line there)
    static QString Tip(const ListingParser* listing, uint16_t address);

private:
    const ListingParser* _listing = nullptr;
    QString _last;  ///< "file:line" of the row above
};
