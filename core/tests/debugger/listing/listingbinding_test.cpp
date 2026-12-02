/// @file listingbinding_test.cpp
/// @brief The loaded debug info bound to the machine (phase1-debuginfo-plan.md §3.2): lines by the page mapped at an
/// address, the build's bytes against memory (stale lines), an SLD paired with its listing, either file alone.
///
/// Fixture: unreal-asm's testdata/debuginfo/sjasmplus (sjasmplus 1.23.1, DEVICE ZXSPECTRUM128): code in page 2 at
/// #8000, "nop / ret" in page 1 and "ld hl,table : ld (hl),a / ret" in page 3, both at #C000.

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "debugger/debugmanager.h"
#include "debugger/listing/listingparser.h"
#include "debugger/listing/sourcecontrol.h"
#include "unrealasm/debuginfo/module.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/memory/memory.h"

namespace fs = std::filesystem;

namespace
{
fs::path FixtureDir()
{
    return TestPathHelper::FindProjectRoot() / "core/src/3rdparty/unreal-asm/testdata/debuginfo/sjasmplus";
}

/// Some of the fixture's files in a folder of their own (a file alone, without its pair beside it)
std::string CopyAlone(const std::string& folder, std::initializer_list<const char*> names)
{
    const fs::path dir = TestPathHelper::GetUniqueTestScratchPath(folder);
    fs::create_directories(dir);
    for (const char* name : names)
        fs::copy_file(FixtureDir() / name, dir / name, fs::copy_options::overwrite_existing);
    return dir.string();
}

class ListingBinding_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _memory = _emulator->GetContext()->pMemory;
        _parser = _emulator->GetContext()->pDebugManager->GetListingParser();
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetId());
    }

    /// The build in RAM: every run of bytes the merged debug info knows, at its page
    void LoadBuild(const ListingParser& merged)
    {
        for (const auto& span : merged.GetModule().spans)
            for (size_t i = 0; i < span.bytes.size(); ++i)
                _memory->RAMPageAddress(static_cast<uint16_t>(span.page))[(span.address + i) & 0x3FFF] = span.bytes[i];
    }

    int LineAt(uint16_t address) const
    {
        const ListingLine* line = _parser->FindLineByAddress(address);
        return line != nullptr ? line->lineNumber : -1;
    }

    Emulator* _emulator = nullptr;
    Memory* _memory = nullptr;
    ListingParser* _parser = nullptr;
};
}  // namespace

TEST_F(ListingBinding_Test, AnSldTakesItsListingAndFindsLinesByTheMappedPage)
{
    ASSERT_TRUE(_parser->LoadListing((FixtureDir() / "main.sld").string()));
    ASSERT_EQ(_parser->GetLoadedFiles().size(), 2u) << "main.lst beside it is read too";
    EXPECT_TRUE(_parser->HasSld());
    EXPECT_TRUE(_parser->HasListingFile());
    LoadBuild(*_parser);

    _memory->SetRAMPageToBank2(2);
    _memory->SetRAMPageToBank3(3);
    const ListingSource at = _parser->SourceAt(0xC003);
    ASSERT_NE(at.line, nullptr);
    EXPECT_EQ(at.line->lineNumber, 23);
    EXPECT_EQ(at.line->file, "main.asm");
    EXPECT_EQ(at.line->page, 3);
    ASSERT_NE(at.span, nullptr);
    EXPECT_EQ(at.span->source.columnBegin, 18) << "the second part of the ':' line";
    EXPECT_EQ(at.check, ListingSource::Check::Match);

    _memory->SetRAMPageToBank3(1);
    EXPECT_EQ(LineAt(0xC000), 18) << "page 1's code, not page 3's at the same address";
    _memory->SetRAMPageToBank3(0);
    EXPECT_EQ(LineAt(0xC000), -1) << "page 0 holds none of the build";

    // A macro expansion: the call line; data: the DB line
    EXPECT_EQ(LineAt(0x8004), 9);
    EXPECT_EQ(LineAt(0x8013), 13);
    EXPECT_EQ(_parser->SourceAt(0x8013).span->data, true);
    // ROM holds no build
    EXPECT_EQ(LineAt(0x0000), -1);

    const ListingByteCheck check = _parser->CheckBytes();
    EXPECT_EQ(check.differing, 0u);
    EXPECT_EQ(check.unchecked, 0u);
    EXPECT_EQ(check.matching, _parser->GetModule().spans.size());
}

TEST_F(ListingBinding_Test, BytesThatAreNotTheBuildsMakeTheLineStale)
{
    ASSERT_TRUE(_parser->LoadListing((FixtureDir() / "main.sld").string()));
    LoadBuild(*_parser);
    _memory->RAMPageAddress(3)[0x0003] = 0x00;   // "ld (hl),a" overwritten
    _memory->SetRAMPageToBank3(3);

    const ListingSource at = _parser->SourceAt(0xC003);
    ASSERT_NE(at.line, nullptr);
    EXPECT_TRUE(at.Stale());
    EXPECT_EQ(_parser->SourceAt(0xC000).check, ListingSource::Check::Match) << "the instruction before it is intact";
    EXPECT_EQ(_parser->CheckBytes().differing, 1u);
    // Checked where the build put it, whatever is mapped now
    _memory->SetRAMPageToBank3(0);
    EXPECT_EQ(_parser->CheckBytes().differing, 1u);
}

TEST_F(ListingBinding_Test, AListingAloneTakesTheLineWhoseBytesAreThere)
{
    // The merged module tells where the build goes; then the listing alone, without pages
    ASSERT_TRUE(_parser->LoadListing((FixtureDir() / "main.sld").string()));
    LoadBuild(*_parser);
    const std::string dir = CopyAlone("listing-alone", {"main.lst"});
    ASSERT_TRUE(_parser->LoadListing((fs::path(dir) / "main.lst").string()));
    ASSERT_EQ(_parser->GetLoadedFiles().size(), 1u);
    EXPECT_FALSE(_parser->HasSld());

    _memory->SetRAMPageToBank3(3);
    EXPECT_EQ(LineAt(0xC000), 23);
    EXPECT_EQ(_parser->SourceAt(0xC000).check, ListingSource::Check::Match);
    _memory->SetRAMPageToBank3(1);
    EXPECT_EQ(LineAt(0xC000), 18);
    for (uint16_t offset = 0; offset < 4; ++offset)
        _memory->RAMPageAddress(0)[offset] = 0xFF;   // not "nop" (00) either
    _memory->SetRAMPageToBank3(0);
    EXPECT_TRUE(_parser->SourceAt(0xC000).Stale()) << "neither build's bytes are mapped";
}

TEST_F(ListingBinding_Test, AnSldAloneReadsTheSourceFilesForText)
{
    const std::string dir = CopyAlone("sld-alone", {"main.sld", "main.asm", "inc.asm"});
    ASSERT_TRUE(_parser->LoadListing((fs::path(dir) / "main.sld").string()));
    EXPECT_FALSE(_parser->HasListingFile());
    _memory->SetRAMPageToBank2(2);
    _memory->SetRAMPageToBank3(3);

    const ListingSource at = _parser->SourceAt(0xC000);
    ASSERT_NE(at.line, nullptr);
    EXPECT_EQ(at.line->source, "ld hl,table : ld (hl),a");
    EXPECT_EQ(at.check, ListingSource::Check::Unchecked) << "no bytes without the listing";
    EXPECT_EQ(LineAt(0x8000), 7);
    EXPECT_EQ(_parser->SourceAt(0x8000).line->file, "inc.asm");
    EXPECT_EQ(_parser->CheckBytes().unchecked, _parser->GetModule().spans.size());
    EXPECT_EQ(_parser->GetMainFile(), "main.asm");
    EXPECT_NE(_parser->FindLineByNumber(23), nullptr);
}

/// The one surface layer: the reply every plane gives (REST, MCP through it, CLI, Lua, Python)
TEST_F(ListingBinding_Test, SourceControlRepliesWithPagesColumnsMacroAndStale)
{
    SourceControl control(_emulator->GetContext());
    EXPECT_EQ(control.SourceAt(0x8000).HttpStatus(), 409) << "nothing loaded";
    EXPECT_EQ(control.Load("no-such-file.sld").HttpStatus(), 400);

    const SourceReply load = control.Load((FixtureDir() / "main.sld").string());
    ASSERT_TRUE(load.Ok()) << load.message;
    ASSERT_NE(load.body.find("files"), nullptr);
    EXPECT_EQ(load.body.find("files")->size(), 2u);
    ASSERT_NE(load.body.find("device"), nullptr);
    EXPECT_EQ(load.body.find("device")->find("page_size")->i, 16384);
    EXPECT_GT(load.body.find("labels")->size(), 0u);

    LoadBuild(*_parser);
    _memory->RAMPageAddress(2)[0x0004] ^= 0xFF;   // the macro's "out (254),a"
    _memory->SetRAMPageToBank2(2);
    const SourceReply at = control.SourceAt(0x8004, 1);
    ASSERT_TRUE(at.Ok()) << at.message;
    const StateNode& line = *at.body.find("line");
    EXPECT_EQ(line.find("line")->i, 9);
    EXPECT_EQ(line.find("page")->i, 2);
    EXPECT_EQ(line.find("macro_file")->s, "inc.asm");
    EXPECT_EQ(line.find("macro_line")->i, 4);
    EXPECT_EQ(line.find("check")->s, "differs");
    EXPECT_TRUE(at.body.find("stale")->b);
    EXPECT_EQ(at.body.find("context")->size(), 3u) << "lines 8..10";

    const SourceReply status = control.Status();
    EXPECT_TRUE(status.body.find("loaded")->b);
    EXPECT_EQ(status.body.find("check")->find("differing")->i, 1);
    _memory->SetRAMPageToBank3(0);
    EXPECT_EQ(control.SourceAt(0x0000).HttpStatus(), 404) << "ROM";
}
