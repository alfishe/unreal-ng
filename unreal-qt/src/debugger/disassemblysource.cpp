#include "disassemblysource.h"

#include "debugger/listing/listingparser.h"
#include "debugger/listing/sourcetip.h"

DisassemblySourceColumn::DisassemblySourceColumn(const ListingParser* listing)
    : _listing(listing != nullptr && listing->IsLoaded() ? listing : nullptr)
{
}

DisassemblySourceCell DisassemblySourceColumn::Row(uint16_t address)
{
    DisassemblySourceCell cell;
    if (_listing == nullptr)
        return cell;
    // Copied under the parser's lock, never waiting for a load (busy: shown again at the next refresh)
    const ListingSourceInfo info = _listing->SourceInfoAt(address);
    if (!info.found)
    {
        _last.clear();
        return cell;
    }
    const QString pos = QString::fromStdString(info.file) + QLatin1Char(':') + QString::number(info.line);
    const QString text = QString::fromStdString(info.text).trimmed();
    if (pos != _last)
    {
        cell.pos = pos;
        cell.text = text;
    }
    _last = pos;
    cell.found = true;
    cell.stale = info.Stale();
    return cell;
}

QString DisassemblySourceColumn::Tip(const ListingParser* listing, uint16_t address)
{
    return QString::fromStdString(sourcetip::At(listing, address));
}
