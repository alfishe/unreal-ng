// The disassembly's source column (Debug > Metadata > Source Lines; phase1-debuginfo-plan.md §3.4): the source line
// where it starts, by the page mapped at the address, a stale row marked. Fixture: unreal-asm's sjasmplus SLD + listing
// (code in page 2 at #8000). Runtime: one machine, no frames

#include <gtest/gtest.h>

#include <algorithm>
#include <iterator>
#include <memory>

#include "_helpers/testpathhelper.h"
#include "debugger/debugmanager.h"
#include "debugger/disassemblysource.h"
#include "debugger/listing/listingparser.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/memory/memory.h"

class DisassemblySource_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("disasm-source-test", "PENTAGON",
                                                                            LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _parser = _emulator->GetContext()->pDebugManager->GetListingParser();
        _memory = _emulator->GetContext()->pMemory;
    }
    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetUUID());
    }
    std::shared_ptr<Emulator> _emulator;
    ListingParser* _parser = nullptr;
    Memory* _memory = nullptr;
};

TEST_F(DisassemblySource_Test, TheLineWhereItStartsAndAStaleRowMarked)
{
    EXPECT_FALSE(DisassemblySourceColumn(_parser).Row(0x8000).found) << "nothing loaded: no column";
    EXPECT_TRUE(DisassemblySourceColumn::Tip(_parser, 0x8000).isEmpty());

    const auto fixture = TestPathHelper::FindProjectRoot() / "core/src/3rdparty/unreal-asm/testdata/debuginfo/sjasmplus";
    ASSERT_TRUE(_parser->LoadListing((fixture / "main.sld").string()));
    // main.lst at #8000 (page 2): ret / di / ld a,2 / out (254),a / call helper / jr .loop
    const uint8_t build[] = {0xC9, 0xF3, 0x3E, 0x02, 0xD3, 0xFE, 0xCD, 0x00, 0x80, 0x18, 0xFE};
    std::copy(std::begin(build), std::end(build), _memory->RAMPageAddress(2));
    _memory->SetRAMPageToBank2(2);

    // The rows of the macro line "border 2" (#8002 ld a,2 / #8004 out): its position once, found on both
    DisassemblySourceColumn column(_parser);
    const DisassemblySourceCell first = column.Row(0x8002);
    EXPECT_EQ(first.pos, QStringLiteral("main.asm:9"));
    EXPECT_TRUE(first.text.startsWith(QStringLiteral("border 2"))) << first.text.toStdString();
    EXPECT_FALSE(first.stale);
    const DisassemblySourceCell second = column.Row(0x8004);
    EXPECT_TRUE(second.found && second.pos.isEmpty()) << "the same source line";

    // The tooltip: page and macro line, the row's line highlighted in the middle of lines 5-13 of main.asm
    const QString tip = DisassemblySourceColumn::Tip(_parser, 0x8004);
    EXPECT_TRUE(tip.contains(QStringLiteral("page 2")) && tip.contains(QStringLiteral("macro inc.asm:4")))
        << tip.toStdString();
    EXPECT_TRUE(tip.contains(QStringLiteral("<b>9</b>")) && tip.contains(QStringLiteral("background-color")))
        << "line 9 highlighted: " << tip.toStdString();
    EXPECT_TRUE(tip.contains(QStringLiteral(">7&nbsp;")) && tip.contains(QStringLiteral(">12&nbsp;")))
        << "lines before and after: " << tip.toStdString();
    EXPECT_FALSE(tip.contains(QStringLiteral("Stale")));
    EXPECT_EQ(column.Row(0x8006).pos, QStringLiteral("main.asm:10"));

    // "out (254),a" overwritten: its row is stale
    _memory->RAMPageAddress(2)[4] = 0x00;
    const DisassemblySourceCell stale = DisassemblySourceColumn(_parser).Row(0x8004);
    EXPECT_TRUE(stale.stale);
    EXPECT_TRUE(DisassemblySourceColumn::Tip(_parser, 0x8004).contains(QStringLiteral("Stale")));
    // ROM: no source
    EXPECT_FALSE(DisassemblySourceColumn(_parser).Row(0x0000).found);
}
