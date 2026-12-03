#include "sourcetip.h"

#include "debugger/listing/listingparser.h"

namespace sourcetip
{
namespace
{
std::string Escape(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text)
    {
        switch (c)
        {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\t': out += "    "; break;
            case '\r': break;
            default: out += c;
        }
    }
    return out;
}
}  // namespace

std::string Html(const ListingSourceInfo& info)
{
    if (!info.found)
        return {};
    std::string html = "<b>" + Escape(info.file) + ":" + std::to_string(info.line);
    if (info.column > 0)
        html += ":" + std::to_string(info.column);
    html += "</b>";
    if (info.page >= 0)
        html += " &middot; page " + std::to_string(info.page);
    if (!info.macroFile.empty())
        html += " &middot; macro " + Escape(info.macroFile) + ":" + std::to_string(info.macroLine);
    if (info.Stale())
        html += "<br><span style=\"color:#c03000\"><b>Stale</b>: the bytes in memory are not the build's (another "
                "build, not loaded yet, or overwritten): reassemble or reload</span>";

    // The context: line numbers and text in a fixed font, the row's own line on a highlighted band
    html += "<table cellspacing=\"0\" cellpadding=\"1\" style=\"font-family:monospace; white-space:pre\">";
    const auto row = [&html](int line, const std::string& text, bool current, bool stale) {
        const char* style = current ? (stale ? " style=\"background-color:#ffd8c8; color:#000000\""
                                             : " style=\"background-color:#fff3a0; color:#000000\"")
                                    : "";
        html += std::string("<tr") + style + "><td align=\"right\">" + (current ? "<b>" : "") + std::to_string(line) +
                (current ? "</b>" : "") + "&nbsp;</td><td>" + (current ? "<b>" : "") + Escape(text) +
                (current ? "</b>" : "") + "&nbsp;</td></tr>";
    };
    if (info.context.empty())
        row(info.line, info.text, true, info.Stale());
    for (const ListingSourceInfo::ContextLine& line : info.context)
        row(line.line, line.text, line.current, info.Stale());
    html += "</table>";
    return html;
}

std::string At(const ListingParser* parser, uint16_t address, int context)
{
    if (parser == nullptr || !parser->IsLoaded())
        return {};
    return Html(parser->SourceInfoAt(address, context));
}
}  // namespace sourcetip
