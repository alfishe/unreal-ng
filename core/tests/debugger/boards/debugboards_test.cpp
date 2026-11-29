// Device boards (debugger-model widget catalog §4, gs-debugger N4 / N8): the GS-slot card publishes its hardware as
// boards built on read; the NeoGS SD board inserts and ejects through the media manager's slot `sd.ngs`

#include "debugger/boards/debugboards.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/gsslot.h"
#include "_helpers/neogstestsdcard.h"
#include "_helpers/scratchfolder.h"
#include "_helpers/soundcardscope.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/media/mediamanager.h"
#include "emulator/sound/chips/neogs/soundchip_neogs.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/devicecatalog.h"

namespace
{

/// ATM710 fits a General Sound card by default (data/configs/atm710/unreal.ini)
constexpr const char* kGsCapableModel = "ATM710";

class DebugBoards_Test : public ::testing::Test
{
protected:
    SoundCardScope _gs{TestSound::GeneralSound};  // first: the GS slot must be fitted when the machine is created
    std::unique_ptr<ScratchFatImage> _image;      // outlives the emulator
    Emulator* _emulator = nullptr;
    EmulatorContext* _ctx = nullptr;

    void SetUp() override
    {
        _image = MakeNeoGSTestSd(NeoGSTestSd::Fat16Mbr);
        ASSERT_TRUE(_image->ok()) << _image->error();
        _emulator = EmulatorTestHelper::CreateStandardEmulator(kGsCapableModel, LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _ctx = _emulator->GetContext();
        ASSERT_TRUE(FitGeneralSoundCard(_ctx->pSoundManager, GSTypeKind::Z80));
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    /// A control's value in a values-only read
    static const StateNode& Value(const DebugBoardReply& reply, const std::string& control)
    {
        static const StateNode kMissing;
        const StateNode* values = reply.body.find("values");
        const StateNode* v = values ? values->find(control) : nullptr;
        EXPECT_NE(v, nullptr) << "no control " << control;
        return v ? *v : kMissing;
    }

    /// The ids List gives, of one source: the hand-written device boards, or the catalog reports converted
    std::string Ids(const std::string& source = "device") const
    {
        std::string ids;
        const DebugBoardReply list = DebugBoards::List(_ctx); // the items live in it
        for (const StateNode& b : list.body.find("boards")->items)
            if (b.find("source")->s == source)
                ids += (ids.empty() ? "" : " ") + b.find("id")->s;
        return ids;
    }
};

} // namespace

/// The classic card: one board, its mailbox and channels; another id is not found and the error lists the boards
TEST_F(DebugBoards_Test, TheClassicCardPublishesTheGsBoard)
{
    EXPECT_EQ(Ids(), "gs gs_stats");
    const DebugBoardReply board = DebugBoards::Read(_ctx, "gs");
    ASSERT_EQ(board.status, 200) << board.text;
    EXPECT_EQ(board.body.find("cpu")->s, "gs");
    EXPECT_NE(board.text.find("Mailbox"), std::string::npos) << board.text;

    const DebugBoardReply values = DebugBoards::Read(_ctx, "gs", /*valuesOnly=*/true);
    const GeneralSoundCard* gs = _ctx->pSoundManager->getGeneralSound();
    EXPECT_EQ(Value(values, "mpag").i, gs->getMPAG());
    EXPECT_EQ(Value(values, "status").i, gs->getStatusRaw());
    EXPECT_EQ(Value(values, "channels[3].volume").i, gs->getChannelVolume(3));
    EXPECT_EQ(values.body.find("columns"), nullptr) << "values only";

    const DebugBoardReply missing = DebugBoards::Read(_ctx, "neogs");
    EXPECT_EQ(missing.status, 404);
    EXPECT_NE(missing.text.find("Boards: gs"), std::string::npos) << missing.text;
}

/// N4: the NeoGS card's boards carry its state, the same numbers as neogsState
TEST_F(DebugBoards_Test, TheNeoGSBoardsCarryTheCardsState)
{
    ASSERT_TRUE(FitNeoGSWithSd(_ctx, _image->path()));
    EXPECT_EQ(Ids(), "neogs neogs_dma neogs_sd neogs_mp3 neogs_flash gs_stats");
    _emulator->RunNFrames(3, /*skipBreakpoints=*/true);

    NeoGSStateInfo s;
    ASSERT_TRUE(_ctx->pSoundManager->getGeneralSound()->neogsState(s));
    const DebugBoardReply neogs = DebugBoards::Read(_ctx, "neogs", true);
    EXPECT_EQ(Value(neogs, "gscfg0").i, s.gscfg0);
    EXPECT_EQ(Value(neogs, "clock_hz").i, s.clockHz);
    EXPECT_EQ(Value(neogs, "pages[1]").i, s.pages[1]);
    EXPECT_EQ(Value(neogs, "sstat").i, s.sstat);
    EXPECT_EQ(Value(neogs, "sstat").i & 0x02, 0) << "/SD_DET low: a card is in";
    EXPECT_EQ(Value(neogs, "channels[7].volume").i, _ctx->pSoundManager->getGeneralSound()->getChannelVolume(7));
    EXPECT_EQ(Value(neogs, "flash_title").s, s.flashTitle);

    const DebugBoardReply dma = DebugBoards::Read(_ctx, "neogs_dma", true);
    EXPECT_EQ(Value(dma, "zx.mode").s, s.zxMode);
    EXPECT_EQ(Value(dma, "zx.next_byte").i, s.zxNextByte);
    EXPECT_EQ(Value(dma, "modules[sd].address").i, s.dmaAddress[1] & 0x1FFFFF);
    // DMA_MOD numbers the modules from 1 (1 ZX, 2 SD, 3 MP3); 0 selects none
    const char* const modules[3] = {"modules[zx].selected", "modules[sd].selected", "modules[mp3].selected"};
    for (int m = 0; m < 3; m++)
        EXPECT_EQ(Value(dma, modules[m]).b, s.dmaSelect == m + 1) << modules[m] << ", DMA_MOD " << int(s.dmaSelect);

    const DebugBoardReply sd = DebugBoards::Read(_ctx, "neogs_sd", true);
    EXPECT_TRUE(Value(sd, "present").b);
    EXPECT_EQ(Value(sd, "source").s, _image->path());
    EXPECT_EQ(Value(sd, "source_type").s, "image");
    EXPECT_EQ(Value(sd, "size_bytes").i, int64_t(s.sdSizeBytes));

    const DebugBoardReply mp3 = DebugBoards::Read(_ctx, "neogs_mp3", true);
    EXPECT_EQ(mp3.body.find("available")->b, s.mp3Fitted);
    EXPECT_EQ(Value(mp3, "sci[11]").i, s.mp3Sci[11]);

    const DebugBoardReply flash = DebugBoards::Read(_ctx, "neogs_flash");
    ASSERT_EQ(flash.status, 200);
    EXPECT_NE(flash.text.find("actions: save"), std::string::npos) << flash.text;
}

/// P5.5: the Paging group names MPAGEX and says whether extended paging is on
TEST_F(DebugBoards_Test, TheNeoGSPagingGroupNamesMpagEx)
{
    ASSERT_TRUE(FitNeoGSWithSd(_ctx, _image->path()));
    auto* card = dynamic_cast<SoundChip_NeoGS*>(_ctx->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    DebugBoardReply neogs = DebugBoards::Read(_ctx, "neogs", true);
    EXPECT_FALSE(Value(neogs, "extended_paging").b);

    card->memory().setConfig(0x01 | NeoGSMemory::CFG_EXPAG);
    card->memory().writeMpagEx(0x05);
    neogs = DebugBoards::Read(_ctx, "neogs", true);
    EXPECT_TRUE(Value(neogs, "extended_paging").b);
    EXPECT_EQ(Value(neogs, "mpagex").i, 0x05);
    const DebugBoardReply full = DebugBoards::Read(_ctx, "neogs");
    EXPECT_NE(full.text.find("MPAGEX=#05"), std::string::npos) << full.text;
    EXPECT_NE(full.text.find("MPAGEX window 3"), std::string::npos) << full.text;
}

/// N8: a folder inserted through the SD board is the medium of the slot `sd.ngs`; eject empties it
TEST_F(DebugBoards_Test, TheSdBoardInsertsAFolderThroughTheMediaManager)
{
    ASSERT_TRUE(FitNeoGSWithSd(_ctx, _image->path()));
    ScratchFolder folder("debugboards-sd-folder");
    folder.File("README.TXT", "a host folder as the NeoGS SD card\n");
    const auto u8 = folder.Path().u8string();
    const std::string path(u8.begin(), u8.end());

    const DebugBoardReply eject = DebugBoards::Action(_ctx, "neogs_sd", "eject", "");
    ASSERT_EQ(eject.status, 200) << eject.text;
    EXPECT_FALSE(_ctx->pMediaManager->Info(SoundChip_NeoGS::SD_SLOT_ID)->present);
    EXPECT_FALSE(Value(DebugBoards::Read(_ctx, "neogs_sd", true), "present").b);

    const DebugBoardReply insert = DebugBoards::Action(_ctx, "neogs_sd", "insert", path);
    ASSERT_EQ(insert.status, 200) << insert.text;
    const std::optional<SlotInfo> slot = _ctx->pMediaManager->Info(SoundChip_NeoGS::SD_SLOT_ID);
    ASSERT_TRUE(slot && slot->present);
    EXPECT_EQ(slot->source, path) << "the media list shows the folder in sd.ngs";
    const DebugBoardReply sd = DebugBoards::Read(_ctx, "neogs_sd", true);
    EXPECT_TRUE(Value(sd, "present").b);
    EXPECT_EQ(Value(sd, "source_type").s, "folder");

    EXPECT_EQ(DebugBoards::Action(_ctx, "neogs_sd", "insert", "").status, 400);
    EXPECT_EQ(DebugBoards::Action(_ctx, "neogs_sd", "format", "").status, 404);
    EXPECT_EQ(DebugBoards::Action(_ctx, "neogs_sd", "insert", path + ".missing").status, 422);
    EXPECT_EQ(DebugBoards::Action(_ctx, "gs", "eject", "").status, 404) << "the classic card has no SD board";
}

/// Every available device catalog report follows the hand-written boards as a board of its own (id = the catalog id),
/// converted on read; the reports a hand-written board covers are not repeated
TEST_F(DebugBoards_Test, CatalogReportsFollowAsBoards)
{
    const DebugBoardReply list = DebugBoards::List(_ctx);
    const std::vector<StateNode>& boards = list.body.find("boards")->items;
    ASSERT_GE(boards.size(), 3u);
    EXPECT_EQ(boards[0].find("id")->s, "gs") << "the hand-written boards first";
    const std::string catalog = " " + Ids("catalog") + " ";
    EXPECT_NE(catalog.find(" screen "), std::string::npos) << catalog;
    EXPECT_NE(catalog.find(" execution "), std::string::npos) << catalog;
    for (const char* covered : {" gs ", " gs-stats ", " ms-gs-stats "})
        EXPECT_EQ(catalog.find(covered), std::string::npos) << covered << "in" << catalog << " (a hand-written board covers it)";
    EXPECT_EQ(catalog.find(" next "), std::string::npos) << "an absent report is no board";
    EXPECT_NE(list.text.find("screen - Screen (cpu main)"), std::string::npos) << list.text;

    const DebugBoardReply screen = DebugBoards::Read(_ctx, "screen");
    ASSERT_EQ(screen.status, 200) << screen.text;
    EXPECT_EQ(screen.body.find("source")->s, "catalog");
    EXPECT_EQ(screen.body.find("cpu")->s, "main");
    EXPECT_TRUE(screen.body.find("available")->b);
    const StateNode& groups = *screen.body.find("columns")->items[0].find("groups");
    ASSERT_FALSE(groups.items.empty());
    EXPECT_EQ(groups.items[0].find("title")->s, "general");
    EXPECT_NE(screen.text.find("screen - Screen"), std::string::npos) << screen.text;
    const DebugBoardReply values = DebugBoards::Read(_ctx, "screen", /*valuesOnly=*/true);
    ASSERT_EQ(values.status, 200);
    EXPECT_GT(values.body.find("values")->size(), 0u);
    EXPECT_EQ(values.body.find("columns"), nullptr);

    const DebugBoardReply next = DebugBoards::Read(_ctx, "next");
    EXPECT_EQ(next.status, 404);
    EXPECT_NE(next.text.find("not on this machine"), std::string::npos) << next.text;
    EXPECT_EQ(DebugBoards::Read(_ctx, "gs-stats").body.find("error") != nullptr, true) << "covered: not a board";
    const DebugBoardReply action = DebugBoards::Action(_ctx, "screen", "eject", "");
    EXPECT_EQ(action.status, 404);
    EXPECT_NE(action.text.find("has no actions"), std::string::npos) << action.text;
}

namespace
{
/// A control of a built board by id; null when there is none
const StateNode* Control(const StateNode& board, const std::string& id, std::string* group = nullptr)
{
    for (const StateNode& column : board.find("columns")->items)
        for (const StateNode& g : column.find("groups")->items)
            for (const StateNode& c : g.find("controls")->items)
                if (c.find("id")->s == id)
                {
                    if (group)
                        *group = g.find("title")->s;
                    return &c;
                }
    return nullptr;
}

std::string TypeOf(const StateNode& board, const std::string& id)
{
    const StateNode* c = Control(board, id);
    return c ? c->find("type")->s : std::string("(none)");
}
} // namespace

/// The converter maps by type, groups by object, and says what its caps left out
TEST(DebugBoardsCatalog, TheConverterMapsTypesGroupsAndCaps)
{
    StateNode report = StateNode::Object();
    report["available"] = true;
    report["device"] = "Test chip";
    report["enabled"] = true;
    report["count"] = 42;
    report["value"] = 0x7F;
    report["value_hex"] = "#7F";
    report["pc"] = 0x1234;
    report["ratio"] = 0.5;
    report["nothing"] = StateNode();
    StateNode bytes = StateNode::Array();
    for (int i = 0; i < 70; i++)
        bytes.push(i);
    report["bytes"] = bytes;
    report["config"]["mode"] = "fast";
    report["config"]["dac"]["on"] = false;
    StateNode chips = StateNode::Array();
    for (int i = 0; i < 20; i++)
    {
        StateNode chip = StateNode::Object();
        chip["volume"] = i;
        chips.push(std::move(chip));
    }
    report["chips"] = chips;

    const DeviceState::ReportEntry entry{"test", "Test device", "state/test", "state test", "test_state", "test",
                                         nullptr, nullptr, nullptr};
    const StateNode board = DebugBoards::CatalogBoard(entry, report).Build(false);
    EXPECT_EQ(board.find("id")->s, "test");
    EXPECT_EQ(board.find("device")->s, "Test chip");
    EXPECT_TRUE(board.find("available")->b);
    EXPECT_EQ(Control(board, "available"), nullptr) << "the board's own field";
    EXPECT_EQ(Control(board, "nothing"), nullptr);
    EXPECT_EQ(TypeOf(board, "enabled"), "bool");
    EXPECT_EQ(TypeOf(board, "count"), "dec");
    EXPECT_EQ(TypeOf(board, "value"), "hex8") << "the report's hex text gives the format";
    EXPECT_EQ(Control(board, "value_hex"), nullptr) << "and is not repeated";
    EXPECT_EQ(TypeOf(board, "pc"), "hex16") << "an address by name";
    EXPECT_EQ(TypeOf(board, "ratio"), "text");
    EXPECT_EQ(TypeOf(board, "device"), "text");
    const StateNode* compact = Control(board, "bytes");
    ASSERT_NE(compact, nullptr);
    EXPECT_EQ(compact->find("value")->s.rfind("0 1 2 ", 0), 0u) << compact->find("value")->s;
    EXPECT_NE(compact->find("value")->s.find("(6 more)"), std::string::npos) << compact->find("value")->s;

    std::string group;
    ASSERT_NE(Control(board, "count", &group), nullptr);
    EXPECT_EQ(group, "general");
    ASSERT_NE(Control(board, "config.mode", &group), nullptr);
    EXPECT_EQ(group, "config");
    ASSERT_NE(Control(board, "config.dac.on", &group), nullptr);
    EXPECT_EQ(group, "config.dac");
    ASSERT_NE(Control(board, "chips[15].volume", &group), nullptr);
    EXPECT_EQ(group, "chips[15]");
    EXPECT_EQ(Control(board, "chips[16].volume"), nullptr) << "kCatalogArrayGroups elements";
    const StateNode* dropped = Control(board, "chips.not_shown", &group);
    ASSERT_NE(dropped, nullptr);
    EXPECT_EQ(group, "not shown");
    EXPECT_NE(dropped->find("value")->s.find("4 of 20"), std::string::npos) << dropped->find("value")->s;

    const std::string text = DebugBoards::Text(board);
    EXPECT_NE(text.find("value: #7F"), std::string::npos) << text;
    EXPECT_NE(text.find("pc: #1234"), std::string::npos) << text;

    report["available"] = false;
    EXPECT_FALSE(DebugBoards::CatalogBoard(entry, report).Build(true).find("available")->b);
}
