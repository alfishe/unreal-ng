/// @file listingparser_test.cpp
/// @brief Unit tests for the sjasmplus .lst ListingParser (M7h / M9).
///
/// Writes small .lst fixtures to the runtime directory and verifies the
/// row grammar: line-number + address + hex-pair byte tokens + source text,
/// continuation-row merging (explicit line number and anonymous address-only
/// rows), address→line mapping, statistics, and file error handling.

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "unrealasm/symbols/symbol.h"
#include "debugger/listing/listingparser.h"
#include "emulator/emulator.h"
#include "emulator/emulatormanager.h"
#include "emulator/emulatorcontext.h"

namespace
{

/// Basic listing: 7 source lines, 6 emitting code (line 4 is a bare label)
const char* const kBasicListing = "1 8000: C3 05 80 jp start\n"
                                  "2 8003: 00        nop\n"
                                  "3 8004: AF        xor a\n"
                                  "4 start:\n"
                                  "5 8005: D3 FE     out (0xFE),a\n"
                                  "6 8007: 3D        dec a\n"
                                  "7 8008: 18 FB     jr start\n";

const char* const kMergedListing = "5 8005: 01 02 03 04\n"
                                   "5 8009: 05 06\n";

const char* const kAnonymousContinuation = "1 8000: 01 02\n"
                                           "   8002: 03\n";

class ListingParser_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _context = new EmulatorContext(LoggerLevel::LogError);
        _parser = new ListingParser(_context);
    }

    void TearDown() override
    {
        delete _parser;
        delete _context;
        for (const std::string& path : _tempFiles)
        {
            std::remove(path.c_str());
        }
    }

    /// Writes fixture text to a file in the runtime directory and returns the path
    std::string WriteListing(const std::string& name, const char* content)
    {
        std::string path = TestPathHelper::GetUniqueTestScratchPath(name);
        std::ofstream out(path, std::ios::binary);
        out << content;
        out.close();
        _tempFiles.push_back(path);
        return path;
    }

    EmulatorContext* _context = nullptr;
    ListingParser* _parser = nullptr;
    std::vector<std::string> _tempFiles;
};

} // namespace

TEST_F(ListingParser_Test, ParsesBasicListing_StatisticsAndLookup)
{
    std::string path = WriteListing("test_listing_basic.lst", kBasicListing);
    ASSERT_TRUE(_parser->LoadListing(path));

    EXPECT_TRUE(_parser->IsLoaded());
    EXPECT_EQ(_parser->GetSourcePath(), path);
    EXPECT_EQ(_parser->GetLineCount(), 7u);
    EXPECT_EQ(_parser->GetCodeLineCount(), 6u);
    EXPECT_EQ(_parser->GetTotalBytes(), 10u); // 3+1+1+2+1+2
    EXPECT_EQ(_parser->GetMinAddress(), 0x8000);
    EXPECT_EQ(_parser->GetMaxAddress(), 0x8009); // 0x8008 + 2 bytes - 1
}

TEST_F(ListingParser_Test, FindLineByNumber_ReturnsSourceAndBytes)
{
    ASSERT_TRUE(_parser->LoadListing(WriteListing("test_listing_lookup.lst", kBasicListing)));

    const ListingLine* line = _parser->FindLineByNumber(5);
    ASSERT_NE(line, nullptr);
    EXPECT_TRUE(line->hasCode);
    EXPECT_EQ(line->addressStart, 0x8005);
    EXPECT_EQ(line->bytes.size(), 2u);
    EXPECT_EQ(line->bytes[0], 0xD3);
    EXPECT_EQ(line->bytes[1], 0xFE);
    EXPECT_EQ(line->source, "out (0xFE),a");

    // Bare label line has no code
    const ListingLine* label = _parser->FindLineByNumber(4);
    ASSERT_NE(label, nullptr);
    EXPECT_FALSE(label->hasCode);
    EXPECT_EQ(label->source, "start:");

    EXPECT_EQ(_parser->FindLineByNumber(99), nullptr);
}

TEST_F(ListingParser_Test, FindLineByAddress_MapsEveryEmittedByte)
{
    ASSERT_TRUE(_parser->LoadListing(WriteListing("test_listing_addr.lst", kBasicListing)));

    // 0x8005-0x8006 belong to line 5 (out (0xFE),a)
    EXPECT_EQ(_parser->FindLineByAddress(0x8005)->lineNumber, 5);
    EXPECT_EQ(_parser->FindLineByAddress(0x8006)->lineNumber, 5);
    // 0x8000-0x8002 belong to line 1 (jp start)
    EXPECT_EQ(_parser->FindLineByAddress(0x8000)->lineNumber, 1);
    EXPECT_EQ(_parser->FindLineByAddress(0x8002)->lineNumber, 1);

    // Address outside the listing → null
    EXPECT_EQ(_parser->FindLineByAddress(0x9000), nullptr);
}

TEST_F(ListingParser_Test, SameLineNumberRows_MergeIntoOneLine)
{
    ASSERT_TRUE(_parser->LoadListing(WriteListing("test_listing_merge.lst", kMergedListing)));

    EXPECT_EQ(_parser->GetLineCount(), 1u);
    const ListingLine* line = _parser->FindLineByNumber(5);
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->bytes.size(), 6u);
    EXPECT_EQ(line->addressStart, 0x8005);
    EXPECT_EQ(line->addressEnd, 0x800A); // 0x8009 + 2 - 1
    EXPECT_EQ(line->bytes[4], 0x05);
    EXPECT_EQ(line->bytes[5], 0x06);
}

TEST_F(ListingParser_Test, AnonymousAddressRow_AppendsToPreviousLine)
{
    ASSERT_TRUE(_parser->LoadListing(WriteListing("test_listing_anon.lst", kAnonymousContinuation)));

    const ListingLine* line = _parser->FindLineByNumber(1);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->bytes.size(), 3u);
    EXPECT_EQ(line->addressEnd, 0x8002);
}

TEST_F(ListingParser_Test, MissingFile_ReturnsFalse)
{
    EXPECT_FALSE(_parser->LoadListing("test_listing_does_not_exist.lst"));
    EXPECT_FALSE(_parser->IsLoaded());
}

TEST_F(ListingParser_Test, Clear_ResetsState)
{
    ASSERT_TRUE(_parser->LoadListing(WriteListing("test_listing_clear.lst", kBasicListing)));
    ASSERT_TRUE(_parser->IsLoaded());

    _parser->Clear();
    EXPECT_FALSE(_parser->IsLoaded());
    EXPECT_EQ(_parser->GetLineCount(), 0u);
    EXPECT_EQ(_parser->FindLineByNumber(1), nullptr);
}

namespace
{
/// Rows as sjasmplus 1.20 prints them (`sjasmplus --lst`): a wrapper .build.asm INCLUDEs game.asm, so line numbers
/// restart in the included file ("22+"), addresses have no colon and the source starts after a 13-column bytes field
/// (".wait" is a local label added in the same columns)
const char* const kSjasmplusListing =
    "# file opened: .build.asm\n"
    "  1   0000              \tDEVICE ZXSPECTRUM48\n"
    "  2   0000              \tINCLUDE \"game.asm\"\n"
    "# file opened: game.asm\n"
    "  9+  0000              ATTR            equ $5800\n"
    " 10+  0000              FONT            equ $3C00           ; ROM character set minus 32 * 8\n"
    " 19+  0000\n"
    " 20+  0000                              org $8000\n"
    " 21+  8000\n"
    " 22+  8000 F3           start:          di\n"
    " 23+  8001 31 00 FD                     ld sp,$FD00\n"
    " 24+  8004 CD 20 80                     call setup_im2\n"
    " 25+  8007 CD 3F 80                     call cls\n"
    " 26+  800A FB                           ei\n"
    " 27+  800B\n"
    " 28+  800B 76           main_loop:      halt\n"
    " 29+  800C 18 FD        .wait:          jr .wait\n"
    "266+  81A6 18 E3                        jr print_str\n"
    "267+  81A8\n"
    "268+  81A8 42 4F 55 4E  label_txt:      db \"BOUNCES \",0\n"
    "268+  81AC 43 45 53 20\n"
    "268+  81B0 00\n"
    "269+  81B1\n"
    "278+  81C7 00 00 00...  score_txt:      ds 8\n"
    "279+  81CF 01           ball_dx:        db 1\n"
    "280+  81D0 01           ball_dy:        db 1\n"
    "281+  81D1 0E           paddle_x:       db 14\n"
    "282+  81D2 00           paddle_cnt:     db 0\n"
    "283+  81D3\n"
    "284+  81D3              end_of_program:\n"
    "285+  81D3\n"
    "# file closed: game.asm\n"
    "  3   81D3              \tSAVESNA \"game.sna\", start\n"
    "  4   81D3\n"
    "# file closed: .build.asm\n";
}  // namespace

TEST_F(ListingParser_Test, SjasmplusListing_MapsTheIncludedProgram)
{
    std::string path = WriteListing("test_listing_sjasmplus.lst", kSjasmplusListing);
    ASSERT_TRUE(_parser->LoadListing(path));

    EXPECT_EQ(_parser->GetMainFile(), "game.asm") << "the file with the code, not the wrapper";
    EXPECT_EQ(_parser->GetMinAddress(), 0x8000);
    EXPECT_EQ(_parser->GetMaxAddress(), 0x81D2);

    const ListingLine* start = _parser->FindLineByAddress(0x8000);
    ASSERT_NE(start, nullptr);
    EXPECT_EQ(start->lineNumber, 22);
    EXPECT_EQ(start->file, "game.asm");
    EXPECT_EQ(start->source, "start:          di");
    EXPECT_EQ(start->bytes, std::vector<uint8_t>({0xF3}));

    const ListingLine* call = _parser->FindLineByAddress(0x8006);
    ASSERT_NE(call, nullptr) << "every byte of a 3-byte instruction maps to its line";
    EXPECT_EQ(call->lineNumber, 24);

    // A DB over three rows is one line; the bytes after "..." of a DS are not printed, so they are not mapped
    const ListingLine* text = _parser->FindLineByAddress(0x81B0);
    ASSERT_NE(text, nullptr);
    EXPECT_EQ(text->lineNumber, 268);
    EXPECT_EQ(text->bytes.size(), 9u);
    EXPECT_EQ(text->addressStart, 0x81A8);
    ASSERT_NE(_parser->FindLineByAddress(0x81C9), nullptr);
    EXPECT_EQ(_parser->FindLineByAddress(0x81CA), nullptr);

    // Line numbers are the main file's: line 3 is game.asm's (a comment), not the wrapper's SAVESNA
    const ListingLine* byNumber = _parser->FindLineByNumber(22);
    ASSERT_NE(byNumber, nullptr);
    EXPECT_EQ(byNumber->addressStart, 0x8000);
    EXPECT_EQ(_parser->FindLineByNumber(3), nullptr) << "not in the fixture's game.asm rows";
    const ListingLine* next = _parser->FindNextCodeLine(27);
    ASSERT_NE(next, nullptr);
    EXPECT_EQ(next->lineNumber, 28);
}

TEST_F(ListingParser_Test, SjasmplusListing_DefinesItsLabels)
{
    std::string path = WriteListing("test_listing_labels.lst", kSjasmplusListing);
    ASSERT_TRUE(_parser->LoadListing(path));

    std::map<std::string, ListingLabel> byName;
    for (const ListingLabel& label : _parser->GetLabels())
        byName[label.name] = label;

    const auto expect = [&](const char* name, uint16_t value, ListingLabel::Kind kind) {
        auto it = byName.find(name);
        ASSERT_NE(it, byName.end()) << name;
        EXPECT_EQ(it->second.value, value) << name;
        EXPECT_EQ(static_cast<int>(it->second.kind), static_cast<int>(kind)) << name;
        EXPECT_EQ(it->second.file, "game.asm") << name;
    };
    expect("start", 0x8000, ListingLabel::Kind::Code);
    expect("main_loop", 0x800B, ListingLabel::Kind::Code);
    expect("main_loop.wait", 0x800C, ListingLabel::Kind::Code);
    expect("label_txt", 0x81A8, ListingLabel::Kind::Data);
    expect("score_txt", 0x81C7, ListingLabel::Kind::Data);
    expect("paddle_x", 0x81D1, ListingLabel::Kind::Data);
    expect("end_of_program", 0x81D3, ListingLabel::Kind::Code);
    expect("ATTR", 0x5800, ListingLabel::Kind::Const);
    expect("FONT", 0x3C00, ListingLabel::Kind::Const);
    EXPECT_EQ(byName.count("DEVICE"), 0u) << "a directive after a tab is no label";
    EXPECT_EQ(byName.count("org"), 0u);
    EXPECT_EQ(byName.size(), 12u);
}

/// The machine's listing puts its labels in the label manager (disassembly, breakpoints and resolve name them) and takes
/// them away with it: agents grepped the .lst for addresses when load_listing gave none (agent efficiency R5)
TEST(ListingParserLabels_Test, TheListingsLabelsNameAddressesUntilItGoes)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    DebugManager* debug = emulator->GetContext()->pDebugManager;
    ListingParser* parser = debug->GetListingParser();
    LabelManager* labels = debug->GetLabelManager();

    const std::string path = TestPathHelper::GetUniqueTestScratchPath("test_listing_publish.lst");
    {
        std::ofstream out(path, std::ios::binary);
        out << kSjasmplusListing;
    }
    ASSERT_TRUE(parser->LoadListing(path));
    auto paddle = labels->GetLabelByName("paddle_x");
    ASSERT_NE(paddle, nullptr);
    EXPECT_EQ(paddle->address, 0x81D1);
    auto at = labels->GetLabelByZ80Address(0x800B);
    ASSERT_NE(at, nullptr);
    EXPECT_EQ(at->name, "main_loop");

    // Loaded again: one set, not two
    ASSERT_TRUE(parser->LoadListing(path));
    size_t sets = 0;
    for (const auto& set : labels->GetSymbolSets())
        sets += set.id.rfind(ListingParser::LABEL_SET_PREFIX, 0) == 0 ? 1 : 0;
    EXPECT_EQ(sets, 1u);

    parser->Clear();
    EXPECT_EQ(labels->GetLabelByName("paddle_x"), nullptr) << "the labels go with the listing";

    std::remove(path.c_str());
    EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetId());
}
