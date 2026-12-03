#pragma once

/// @file sourcetip.h
/// @brief The tooltip of a disassembly row with source-level debug info, for both debuggers (the Qt disassembler,
/// eCat): the row's source line in the middle, highlighted, a few lines of the same file before and after it, its
/// page, the macro line that defined the instruction, and why a stale row is stale. Rich text (Qt tooltips), std only.

#include <cstdint>
#include <string>

class ListingParser;
struct ListingSourceInfo;

namespace sourcetip
{
/// Lines shown before and after the row's line
constexpr int kContextLines = 4;

/// The tooltip of a looked-up line (SourceInfoAt with a context); "" when nothing was found
std::string Html(const ListingSourceInfo& info);

/// The tooltip at an address: the parser's line there in the page mapped now (read under its lock, never waiting:
/// "" while a load holds it); "" without a loaded listing or a line there
std::string At(const ListingParser* parser, uint16_t address, int context = kContextLines);
}  // namespace sourcetip
