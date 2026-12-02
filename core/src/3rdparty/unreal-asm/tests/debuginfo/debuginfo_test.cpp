// Source-level debug info (docs/inprogress/2026-09-21-devtools-roadmap/phase1-debuginfo-plan.md §3.1) on what
// sjasmplus 1.23.1 wrote for testdata/debuginfo/sjasmplus/main.asm: a macro from an INCLUDE, a ':'-joined line, a long
// DB, code in pages 1 and 3 at the same #C000
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "testdata.h"
#include "unrealasm/debuginfo/module.h"

using namespace unrealasm::debuginfo;
using unrealasm::testing::ReadTestData;

namespace
{
ReadResult Sld()
{
    return ReadSld(ReadTestData("debuginfo/sjasmplus/main.sld"));
}

ReadResult Listing()
{
    return ReadListing(ReadTestData("debuginfo/sjasmplus/main.lst"));
}

std::string Where(const DebugModule& m, const LineSpan* span)
{
    return span == nullptr ? "-" : m.File(span->source.file) + ":" + std::to_string(span->source.line);
}

std::vector<uint8_t> Bytes(std::initializer_list<int> values)
{
    std::vector<uint8_t> bytes;
    for (const int v : values)
        bytes.push_back(static_cast<uint8_t>(v));
    return bytes;
}
}  // namespace

TEST(DebugInfo_Test, SldModelKeywordsAndLabels)
{
    const ReadResult r = Sld();
    ASSERT_TRUE(r.ok);
    const DebugModule& m = r.module;
    EXPECT_TRUE(m.fromSld);
    EXPECT_EQ(m.model.pageSize, 0x4000u);
    EXPECT_EQ(m.model.pageCount, 8u);
    EXPECT_EQ(m.model.slots, (std::vector<uint32_t>{0, 0x4000, 0x8000, 0xC000}));
    EXPECT_EQ(m.keywordNames, (std::vector<std::string>{"break", "log"}));
    ASSERT_EQ(m.keywords.size(), 2u);
    EXPECT_EQ(m.keywords[0].text, "; log \"border\"");
    EXPECT_EQ(m.keywords[0].source.line, 9u);
    EXPECT_EQ(m.keywords[1].address, 0x8006u);
    EXPECT_EQ(m.keywords[1].page, 2);
    EXPECT_EQ(m.spans.size(), 11u);   // one per instruction
    EXPECT_FALSE(m.symbols.symbols.empty());
}

TEST(DebugInfo_Test, SldPagesColumnsAndMacroOrigin)
{
    const ReadResult r = Sld();
    const DebugModule& m = r.module;
    // #C000 holds a different line in page 1 and in page 3
    EXPECT_EQ(Where(m, m.Find(1, 0xC000)), "main.asm:18");
    EXPECT_EQ(Where(m, m.Find(3, 0xC000)), "main.asm:23");
    EXPECT_EQ(m.Find(3, 0xC000)->source.columnBegin, 1);
    EXPECT_EQ(m.Find(3, 0xC000)->source.columnEnd, 18);
    EXPECT_EQ(m.Find(3, 0xC003)->source.columnBegin, 18);
    EXPECT_EQ(m.Find(3, 0xC003)->source.columnEnd, 0);
    // The page offset is what counts: the same byte seen through another slot
    EXPECT_EQ(Where(m, m.Find(3, 0x4000)), "main.asm:23");
    EXPECT_EQ(m.Find(0, 0xC000), nullptr);
    // Macro expansion: emitted by the call line, defined in the INCLUDE
    const LineSpan* expansion = m.Find(2, 0x8004);
    ASSERT_NE(expansion, nullptr);
    EXPECT_EQ(Where(m, expansion), "main.asm:9");
    EXPECT_EQ(m.File(expansion->definition.file), "inc.asm");
    EXPECT_EQ(expansion->definition.line, 4u);
    EXPECT_FALSE(m.Find(2, 0x8001)->definition.Known());
    // Lengths without a listing: to the next instruction or label, at most 4; no bytes
    EXPECT_EQ(m.Find(2, 0x8006)->length, 3);   // call helper, up to .loop
    EXPECT_EQ(m.Find(2, 0x8009)->length, 2);   // jr .loop, up to the label table
    EXPECT_EQ(m.Find(2, 0x800B), nullptr);     // data: no instruction record
    EXPECT_TRUE(m.Find(2, 0x8006)->bytes.empty());
    // Both pages' lines at a CPU address
    EXPECT_EQ(m.FindAll(0xC000).size(), 2u);
    EXPECT_EQ(m.FindAll(0x4000).size(), 0u);   // the CPU address must match too
}

TEST(DebugInfo_Test, ListingLinesBytesAndLabels)
{
    const ReadResult r = Listing();
    ASSERT_TRUE(r.ok);
    const DebugModule& m = r.module;
    EXPECT_TRUE(m.fromListing);
    EXPECT_FALSE(m.model.HasDevice());
    // A macro call: the expansion rows join the call line, one run of bytes
    const LineSpan* call = m.Find(-1, 0x8003);
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(Where(m, call), "main.asm:9");
    EXPECT_EQ(call->address, 0x8002u);
    EXPECT_EQ(call->bytes, Bytes({0x3E, 0x02, 0xD3, 0xFE}));
    // A long DB wraps over three rows
    const LineSpan* table = m.Find(-1, 0x8013);
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->address, 0x800Bu);
    EXPECT_EQ(table->length, 9);
    // Lines of the INCLUDE carry its name
    EXPECT_EQ(Where(m, m.Find(-1, 0x8000)), "inc.asm:7");
    // Without pages both #C000 lines are there
    EXPECT_EQ(m.FindAll(0xC000).size(), 2u);
    // Text and the label-only line's address
    uint32_t mainFile = kNoFile;
    for (size_t i = 0; i < m.files.size(); ++i)
        if (m.files[i] == "main.asm")
            mainFile = static_cast<uint32_t>(i);
    const SourceLine* label = m.FindLine(mainFile, 11);
    ASSERT_NE(label, nullptr);
    EXPECT_EQ(label->text, ".loop:");
    EXPECT_TRUE(label->hasAddress);
    EXPECT_EQ(label->address, 0x8009u);
    EXPECT_TRUE(label->spans.empty());
    // Labels as the listing's label column gives them
    bool loop = false;
    for (const auto& s : m.symbols.symbols)
        loop = loop || (s.name == "main.loop" && s.location.offset == 0x8009);
    EXPECT_TRUE(loop);
}

TEST(DebugInfo_Test, MergeGivesPagesBytesAndData)
{
    const ReadResult r = Merge(Sld(), Listing());
    ASSERT_TRUE(r.ok);
    const DebugModule& m = r.module;
    EXPECT_TRUE(m.fromSld && m.fromListing);
    for (const auto& d : r.diagnostics)
        EXPECT_NE(d.severity, unrealasm::Severity::Warning) << d.message;
    // Instructions get their bytes and exact lengths
    const LineSpan* call = m.Find(2, 0x8006);
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->bytes, Bytes({0xCD, 0x00, 0x80}));
    EXPECT_FALSE(call->data);
    // Each part of a ':' line keeps its columns and gets its own bytes
    EXPECT_EQ(m.Find(3, 0xC000)->bytes, Bytes({0x21, 0x0B, 0x80}));
    EXPECT_EQ(m.Find(3, 0xC003)->bytes, Bytes({0x77}));
    EXPECT_EQ(m.Find(3, 0xC003)->source.columnBegin, 18);
    // Page 1 and page 3 keep their own bytes at #C000
    EXPECT_EQ(m.Find(1, 0xC000)->bytes, Bytes({0x00}));
    // The macro's two instructions are two spans with the definition lines
    EXPECT_EQ(m.Find(2, 0x8002)->bytes, Bytes({0x3E, 0x02}));
    EXPECT_EQ(m.Find(2, 0x8004)->definition.line, 4u);
    // The DB: a data span on the page of the code around it
    const LineSpan* table = m.Find(2, 0x8010);
    ASSERT_NE(table, nullptr);
    EXPECT_TRUE(table->data);
    EXPECT_EQ(table->address, 0x800Bu);
    EXPECT_EQ(table->length, 9);
    EXPECT_EQ(Where(m, table), "main.asm:13");
    // The listing's lines, with the SLD's file names
    EXPECT_EQ(m.files.size(), 2u);
    ASSERT_FALSE(m.lines.empty());
    EXPECT_EQ(m.File(m.lines.front().file), "main.asm");
    EXPECT_EQ(m.ByteCount(), 9u + 1 + 1 + 4 + 3 + 2 + 2 + 5);
}

TEST(DebugInfo_Test, MergeOfAnotherBuildSaysSo)
{
    // A listing of a build without the page-3 routine: its instructions keep the guessed lengths, with a warning
    const std::vector<uint8_t> full = ReadTestData("debuginfo/sjasmplus/main.lst");
    std::string listing(full.begin(), full.end());
    listing.resize(listing.find("20    C002"));
    const ReadResult r = Merge(Sld(), ReadListing(std::vector<uint8_t>(listing.begin(), listing.end())));
    ASSERT_TRUE(r.ok);
    bool warned = false;
    for (const auto& d : r.diagnostics)
        warned = warned || d.message.find("3 SLD instructions") != std::string::npos;
    EXPECT_TRUE(warned);
    EXPECT_TRUE(r.module.Find(3, 0xC000)->bytes.empty());
}

TEST(DebugInfo_Test, BadInputs)
{
    EXPECT_FALSE(ReadSld(std::vector<uint8_t>{'x'}).ok);
    EXPECT_FALSE(IsSld(std::vector<uint8_t>{'|', 'S'}));
    EXPECT_FALSE(ReadListing(std::vector<uint8_t>{}).ok);
    const std::string broken = "|SLD.data.version|1\nmain.asm|x||0|2|32768|T|\nmain.asm|1||0|2|99999|T|\nshort|line\n";
    const ReadResult r = ReadSld(std::vector<uint8_t>(broken.begin(), broken.end()));
    EXPECT_TRUE(r.ok);
    EXPECT_TRUE(r.module.spans.empty());
    EXPECT_EQ(r.diagnostics.size(), 2u);   // no source line, not eight fields (the value beyond #FFFF is skipped)
}
