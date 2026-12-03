#include "stdafx.h"

#include "sourcecontrol.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "common/filehelper.h"
#include "debugger/debugmanager.h"
#include "debugger/listing/listingparser.h"
#include "emulator/emulatorcontext.h"
#include "unrealasm/debuginfo/module.h"

namespace
{
const char* Phrase(SourceControlError error)
{
    switch (error)
    {
        case SourceControlError::None: return "";
        case SourceControlError::NotAvailable: return "Internal Error";
        case SourceControlError::BadRequest: return "Bad Request";
        case SourceControlError::NotFound: return "Not Found";
        case SourceControlError::Conflict: return "Conflict";
    }
    return "";
}

const char* CheckName(ListingSource::Check check)
{
    switch (check)
    {
        case ListingSource::Check::Match: return "match";
        case ListingSource::Check::Differs: return "differs";
        case ListingSource::Check::Unchecked: break;
    }
    return "unchecked";
}

void NotLoaded(SourceReply& refusal)
{
    refusal.error = SourceControlError::Conflict;
    refusal.message = "No listing loaded";
    refusal.body["hint"] = "POST /api/v1/emulator/{id}/listing/load first";
}

StateNode CheckNode(const ListingByteCheck& check)
{
    StateNode node = StateNode::Object();
    node["matching"] = static_cast<uint64_t>(check.matching);
    node["differing"] = static_cast<uint64_t>(check.differing);
    node["unmapped"] = static_cast<uint64_t>(check.unmapped);
    node["unchecked"] = static_cast<uint64_t>(check.unchecked);
    return node;
}

/// What is loaded: the files, the model, the counts and the byte check (Load and Status)
void Describe(const ListingParser& parser, StateNode& body)
{
    const unrealasm::debuginfo::DebugModule& module = parser.GetModule();
    body["path"] = parser.GetSourcePath();
    StateNode files = StateNode::Array();
    for (const std::string& file : parser.GetLoadedFiles())
        files.push(file);
    body["files"] = files;
    body["sld"] = parser.HasSld();
    body["listing"] = parser.HasListingFile();
    if (module.model.HasDevice())
    {
        StateNode device = StateNode::Object();
        device["page_size"] = static_cast<uint64_t>(module.model.pageSize);
        device["page_count"] = static_cast<uint64_t>(module.model.pageCount);
        body["device"] = device;
    }
    body["lines"] = static_cast<uint64_t>(parser.GetLineCount());
    body["code_lines"] = static_cast<uint64_t>(parser.GetCodeLineCount());
    body["total_bytes"] = static_cast<uint64_t>(parser.GetTotalBytes());
    body["min_address"] = static_cast<int>(parser.GetMinAddress());
    body["max_address"] = static_cast<int>(parser.GetMaxAddress());
    body["main_file"] = parser.GetMainFile();
    body["keywords"] = static_cast<uint64_t>(module.keywords.size());
    body["check"] = CheckNode(parser.CheckBytes());
}
}  // namespace

StateNode SourceReply::ToValue() const
{
    if (Ok())
        return body;
    StateNode value = StateNode::Object();
    value["error"] = Phrase(error);
    value["message"] = message;
    for (const auto& [key, member] : body.members)
        value[key] = member;
    return value;
}

int SourceReply::HttpStatus() const
{
    switch (error)
    {
        case SourceControlError::None: return 200;
        case SourceControlError::NotAvailable: return 500;
        case SourceControlError::BadRequest: return 400;
        case SourceControlError::NotFound: return 404;
        case SourceControlError::Conflict: return 409;
    }
    return 500;
}

SourceControl::SourceControl(EmulatorContext* context) : _context(context)
{
}

ListingParser* SourceControl::Parser(SourceReply& refusal) const
{
    ListingParser* parser =
        _context != nullptr && _context->pDebugManager != nullptr ? _context->pDebugManager->GetListingParser() : nullptr;
    if (parser == nullptr)
    {
        refusal.error = SourceControlError::NotAvailable;
        refusal.message = "Listing parser not available";
        return nullptr;
    }
    return parser;
}

StateNode SourceControl::LineNode(const ListingLine& line, const ListingParser& parser, const ListingSource* at)
{
    StateNode node = StateNode::Object();
    node["line"] = line.lineNumber;
    if (!line.file.empty())
        node["file"] = line.file;
    node["has_code"] = line.hasCode;
    if (line.hasCode)
    {
        node["address"] = static_cast<int>(line.addressStart);
        node["address_end"] = static_cast<int>(line.addressEnd);
        node["size"] = static_cast<int>(line.bytes.empty() ? line.addressEnd - line.addressStart + 1 : line.bytes.size());
        if (line.page >= 0)
            node["page"] = static_cast<int>(line.page);
    }
    node["source"] = line.source;
    if (at != nullptr && at->span != nullptr)
    {
        const unrealasm::debuginfo::LineSpan& span = *at->span;
        if (span.source.columnBegin != 0)
            node["column"] = static_cast<int>(span.source.columnBegin);
        if (span.source.columnEnd != 0)
            node["column_end"] = static_cast<int>(span.source.columnEnd);
        if (span.definition.Known())
        {
            node["macro_file"] = parser.GetModule().File(span.definition.file);
            node["macro_line"] = static_cast<uint64_t>(span.definition.line);
        }
        if (span.data)
            node["data"] = true;
        node["check"] = CheckName(at->check);
        node["stale"] = at->Stale();
    }
    return node;
}

SourceReply SourceControl::Load(const std::string& path)
{
    SourceReply reply;
    ListingParser* parser = Parser(reply);
    if (parser == nullptr)
        return reply;
    if (!parser->LoadListing(path))
    {
        std::error_code error;
        reply.error = SourceControlError::BadRequest;
        reply.message = std::filesystem::exists(path, error)
                            ? "no debug info in '" + path + "' (an sjasmplus listing --lst or SLD --sld, or rows of line, address, bytes)"
                            : "file not found: '" + path + "'" + FileHelper::RelativePathHint(path);
        return reply;
    }
    const auto lock = parser->ReadLock();
    reply.body["status"] = "success";
    Describe(*parser, reply.body);
    // The labels it defines (also in the label manager as the set "listing:<path>")
    StateNode labels = StateNode::Array();
    for (const ListingLabel& label : parser->GetLabels())
    {
        StateNode item = StateNode::Object();
        item["name"] = label.name;
        item["value"] = static_cast<int>(label.value);
        item["kind"] = label.kind == ListingLabel::Kind::Code ? "code" : label.kind == ListingLabel::Kind::Data ? "data" : "const";
        item["line"] = label.lineNumber;
        if (!label.file.empty())
            item["file"] = label.file;
        labels.push(item);
    }
    reply.body["labels"] = labels;
    return reply;
}

SourceReply SourceControl::SourceAt(uint16_t address, int context)
{
    SourceReply reply;
    ListingParser* parser = Parser(reply);
    if (parser == nullptr)
        return reply;
    const auto lock = parser->ReadLock();
    if (!parser->IsLoaded())
    {
        NotLoaded(reply);
        return reply;
    }
    const ListingSource at = parser->SourceAt(address);
    if (at.line == nullptr)
    {
        char hint[64];
        std::snprintf(hint, sizeof(hint), "Covered code range: 0x%04X-0x%04X", parser->GetMinAddress(), parser->GetMaxAddress());
        reply.error = SourceControlError::NotFound;
        reply.message = parser->HasSld() ? "Address not covered by loaded listing in the page mapped there"
                                         : "Address not covered by loaded listing";
        reply.body["hint"] = hint;
        return reply;
    }
    context = std::clamp(context, 0, 50);
    const int from = at.line->lineNumber - context;
    const int to = at.line->lineNumber + context;
    StateNode lines = StateNode::Array();
    for (const ListingLine& line : parser->GetLines())
        if (line.file == at.line->file && line.lineNumber >= from && line.lineNumber <= to)
            lines.push(LineNode(line, *parser, &line == at.line ? &at : nullptr));

    char hex[8];
    std::snprintf(hex, sizeof(hex), "0x%04X", address);
    reply.body["address"] = static_cast<int>(address);
    reply.body["address_hex"] = hex;
    reply.body["found"] = true;
    reply.body["line"] = LineNode(*at.line, *parser, &at);
    reply.body["stale"] = at.Stale();
    reply.body["context"] = lines;
    reply.body["context_from"] = from;
    reply.body["context_to"] = to;
    reply.body["source_path"] = parser->GetSourcePath();
    return reply;
}

SourceReply SourceControl::Status()
{
    SourceReply reply;
    ListingParser* parser = Parser(reply);
    if (parser == nullptr)
        return reply;
    const auto lock = parser->ReadLock();
    reply.body["loaded"] = parser->IsLoaded();
    if (parser->IsLoaded())
        Describe(*parser, reply.body);
    return reply;
}
