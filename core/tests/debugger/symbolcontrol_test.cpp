#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>

#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/labels/symbolcontrol.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/memory/memory.h"
#include "unrealasm/symbols/symbol.h"

/// The symbol verbs every surface calls (symbols/tdd.md section 8): options, refusals, the reply's fields
class SymbolControl_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _context = std::make_unique<EmulatorContext>(LoggerLevel::LogError);
        _labels = std::make_unique<LabelManager>(_context.get());
    }
    void TearDown() override
    {
        for (const std::string& path : _files)
        {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }

    std::string Write(const std::string& name, const std::string& text)
    {
        const std::string path = TestPathHelper::GetUniqueTestScratchPath(name);
        std::ofstream(path, std::ios::binary) << text;
        _files.push_back(path);
        return path;
    }
    std::string Scratch(const std::string& name)
    {
        _files.push_back(TestPathHelper::GetUniqueTestScratchPath(name));
        return _files.back();
    }
    SymbolReply Run(const std::string& verb, std::map<std::string, std::string> options = {})
    {
        return SymbolControl(_labels.get()).Execute({verb, std::move(options)});
    }

    std::unique_ptr<EmulatorContext> _context;
    std::unique_ptr<LabelManager> _labels;
    std::vector<std::string> _files;
};

TEST_F(SymbolControl_Test, UnknownVerbsAndOptionsAreRefusedTheSameWay)
{
    SymbolReply reply = Run("load");
    EXPECT_EQ(reply.HttpStatus(), 400);
    EXPECT_NE(reply.message.find("verbs: formats, detect, sets, import, export, set, drop, scan, import-live, import-source"), std::string::npos)
        << reply.message;

    reply = Run("import", {{"path", "x.sym"}, {"page", "ram3"}});
    EXPECT_EQ(reply.HttpStatus(), 400);
    EXPECT_NE(reply.message.find("has no option 'page'"), std::string::npos) << reply.message;
    EXPECT_EQ(reply.ToValue().find("error")->s, "Bad Request");

    EXPECT_EQ(Run("import").message, "'import' needs a path or data (the file as base64), not both");
    EXPECT_EQ(Run("import", {{"path", "x.sym"}, {"policy", "merge"}}).HttpStatus(), 400);
    EXPECT_EQ(Run("import", {{"path", "x.sym"}, {"space", "ram"}}).HttpStatus(), 400);
    EXPECT_EQ(Run("export", {{"path", "x.sym"}, {"pages", "keep"}}).HttpStatus(), 400);
    EXPECT_EQ(Run("set", {{"id", "user"}}).message, "'set' needs enabled or priority");
}

TEST_F(SymbolControl_Test, FormatsListEveryCodec)
{
    const SymbolReply reply = Run("formats");
    ASSERT_TRUE(reply.Ok());
    const StateNode& formats = *reply.body.find("formats");
    EXPECT_GE(formats.items.size(), 10u);
    bool native = false;
    for (const StateNode& f : formats.items)
        native = native || (f.find("id")->s == "native" && f.find("family")->s == "native");
    EXPECT_TRUE(native);
}

TEST_F(SymbolControl_Test, ImportReportsTheFormatTheSetAndTheCounts)
{
    const std::string path = Write("game.sym", "8000 START\n8010 LOOP\n");
    SymbolReply reply = Run("import", {{"path", path}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "simple-sym");
    EXPECT_EQ(reply.body.find("set")->s, "file:" + path);
    EXPECT_EQ(reply.body.find("records")->i, 2);
    EXPECT_EQ(reply.body.find("added")->i, 2);
    EXPECT_EQ(reply.body.find("labels")->i, 2);

    // Into a named set at a page, with a base: merged by the policy
    const std::string paged = Write("paged.sym", "0100 P_START\n0110 P_LOOP\n");
    reply = Run("import", {{"path", paged}, {"set", "game"}, {"space", "ram3"}, {"base", "0x10"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("set")->s, "game");
    const auto set = _labels->GetSymbolSets();
    ASSERT_EQ(set.size(), 2u);
    EXPECT_EQ(set[1].symbols.size(), 2u);
    EXPECT_EQ(set[1].symbols[0].location.space.Format(), "ram3");
    EXPECT_EQ(set[1].symbols[0].location.offset, 0x110u);

    // Again with policy fail: the same names at the same places are no conflict
    reply = Run("import", {{"path", paged}, {"set", "game"}, {"space", "ram3"}, {"base", "0x10"}, {"policy", "fail"}});
    EXPECT_TRUE(reply.Ok()) << reply.message;
    // A name moved: policy fail stops, 409
    const std::string moved = Write("moved.sym", "0200 P_START\n");
    reply = Run("import", {{"path", moved}, {"set", "game"}, {"space", "ram3"}, {"policy", "fail"}});
    EXPECT_EQ(reply.HttpStatus(), 409) << reply.message;
    EXPECT_FALSE(reply.body.find("conflicts")->items.empty());

    // A file that is not there
    reply = Run("import", {{"path", Scratch("missing.sym")}});
    EXPECT_EQ(reply.HttpStatus(), 400);
    EXPECT_NE(reply.message.find("Cannot read"), std::string::npos);
}

TEST_F(SymbolControl_Test, SetsCanBeSwitchedReprioritizedAndDropped)
{
    const std::string a = Write("a.sym", "8000 SAME\n");
    const std::string b = Write("b.sym", "9000 SAME\n");
    ASSERT_TRUE(Run("import", {{"path", a}}).Ok());
    ASSERT_TRUE(Run("import", {{"path", b}}).Ok());
    EXPECT_EQ(_labels->GetLabelByName("SAME")->address, 0x9000);

    SymbolReply reply = Run("sets");
    ASSERT_TRUE(reply.Ok());
    ASSERT_EQ(reply.body.find("sets")->items.size(), 2u);
    EXPECT_EQ(reply.body.find("sets")->items[0].find("origin")->find("kind")->s, "file");

    reply = Run("set", {{"id", "file:" + b}, {"enabled", "off"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_FALSE(reply.body.find("set")->find("enabled")->b);
    EXPECT_EQ(_labels->GetLabelByName("SAME")->address, 0x8000);

    reply = Run("set", {{"id", "file:" + b}, {"enabled", "on"}, {"priority", "1"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(_labels->GetLabelByName("SAME")->address, 0x8000);

    EXPECT_EQ(Run("set", {{"id", "nope"}, {"enabled", "on"}}).HttpStatus(), 404);
    EXPECT_TRUE(Run("drop", {{"id", "file:" + a}}).Ok());
    EXPECT_EQ(_labels->GetLabelByName("SAME")->address, 0x9000);
    EXPECT_EQ(Run("drop", {{"id", "file:" + a}}).HttpStatus(), 404);
}

TEST_F(SymbolControl_Test, ExportWritesTheLabelsOrTheNamedSets)
{
    const std::string a = Write("ea.sym", "8000 FROM_A\n");
    const std::string b = Write("eb.sym", "9000 FROM_B\n");
    ASSERT_TRUE(Run("import", {{"path", a}}).Ok());
    ASSERT_TRUE(Run("import", {{"path", b}}).Ok());
    ASSERT_TRUE(_labels->AddLabel("ODD", 0x1234, 0, 0x5678, ""));

    // By the extension: every label as it shows
    const std::string all = Scratch("all.sym");
    SymbolReply reply = Run("export", {{"path", all}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "simple-sym");
    EXPECT_EQ(reply.body.find("written")->i, 3);

    // One set, a named format
    const std::string one = Scratch("one.txt");
    reply = Run("export", {{"path", one}, {"format", "unreal-map"}, {"sets", "file:" + b}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("written")->i, 1);
    std::ifstream in(one, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("FROM_B"), std::string::npos);
    EXPECT_EQ(text.find("FROM_A"), std::string::npos);

    // The native file keeps the sets, read back as they were
    const std::string native = Scratch("store.usym.json");
    reply = Run("export", {{"path", native}, {"format", "native"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    LabelManager other(_context.get());
    ASSERT_TRUE(SymbolControl(&other).Execute({"import", {{"path", native}}}).Ok());
    EXPECT_EQ(other.GetSymbolSets().size(), 3u);
    EXPECT_EQ(other.GetLabelByName("ODD")->bankOffset, 0x5678);
    EXPECT_EQ(other.GetLabelByName("ODD")->type, "");

    EXPECT_EQ(Run("export", {{"path", Scratch("x.sym")}, {"sets", "nope"}}).HttpStatus(), 404);
    EXPECT_EQ(Run("export", {{"path", Scratch("x.unknownext")}}).HttpStatus(), 400);
}

TEST_F(SymbolControl_Test, AnUploadedFileImportsFromItsBase64)
{
    // "8000 START\n9000 LOOP\n" as base64, with the name that picks the format
    SymbolReply reply = Run("import", {{"data", "ODAwMCBTVEFSVAo5MDAwIExPT1AK"}, {"name", "game.sym"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "simple-sym");
    EXPECT_EQ(reply.body.find("set")->s, "upload:game.sym");
    EXPECT_EQ(_labels->GetLabelByName("LOOP")->address, 0x9000);
    EXPECT_EQ(_labels->GetSymbolSets()[0].origin.kind, "upload");

    EXPECT_EQ(Run("import", {{"data", "!!"}, {"name", "x.sym"}}).message, "'data' is no base64");
    EXPECT_EQ(Run("import", {{"data", "AA=="}, {"path", "x.sym"}}).HttpStatus(), 400);
}

TEST_F(SymbolControl_Test, ExportFiltersBySpaceRangeKindAndName)
{
    const std::string file = Write("filter.map", "4000 SCREEN (DATA)\n8000 MAIN (CODE)\n8010 MAIN_LOOP (CODE)\n9000 TABLE (DATA)\n");
    ASSERT_TRUE(Run("import", {{"path", file}}).Ok());
    const auto written = [&](std::map<std::string, std::string> options) {
        options["path"] = Scratch("filtered.sym");
        const SymbolReply reply = Run("export", options);
        EXPECT_TRUE(reply.Ok()) << reply.message;
        return reply.Ok() ? reply.body.find("written")->i : -1;
    };
    EXPECT_EQ(written({}), 4);
    EXPECT_EQ(written({{"from", "#8000"}, {"to", "0x8FFF"}}), 2);
    EXPECT_EQ(written({{"kinds", "data"}}), 2);
    EXPECT_EQ(written({{"name", "MAIN*"}}), 2);
    EXPECT_EQ(written({{"name", "?ABLE"}, {"kinds", "data,code"}}), 1);
    EXPECT_EQ(written({{"space", "cpu:main"}}), 4);
    EXPECT_EQ(written({{"space", "ram3"}}), 0);
    EXPECT_EQ(Run("export", {{"path", Scratch("x.sym")}, {"from", "#10000"}}).HttpStatus(), 400);
}

// Long tier: the ALASM project on TheLink.trd, read and assembled four times (~3 s). The default run imports the
// one-file text source only; the disk project's import runs by default in SymbolControl_Machine_Test (once, ~1 s).
TEST_F(SymbolControl_Test, TheLabelsOfASourceComeWithTheirValues)
{
    // A text source of one file
    const std::string text = Write("probe.asm", "        org #8000\nstart:  ld a,1\nloop:   jr loop\n");
    SymbolReply reply = Run("import-source", {{"path", text}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(_labels->GetLabelByName("loop")->address, 0x8002);
    EXPECT_EQ(Run("import-source", {{"path", Scratch("none.asm")}}).HttpStatus(), 404);
    if (!TestTier::Long())
        return;

    const std::string disk = (TestPathHelper::FindProjectRoot() / "testdata" / "machines" / "pentagon1024sl" / "TheLink.trd").string();
    // Several sources and no main: refused with the list
    reply = Run("import-source", {{"path", disk}});
    EXPECT_EQ(reply.HttpStatus(), 400);
    ASSERT_NE(reply.body.find("sources"), nullptr);
    EXPECT_GT(reply.body.find("sources")->items.size(), 10u);

    reply = Run("import-source", {{"path", disk}, {"main", "GSTUNNE4"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("dialect")->s, "alasm");
    EXPECT_EQ(reply.body.find("set")->s, "source:" + disk + ":GSTUNNE4");
    EXPECT_TRUE(reply.body.find("complete")->b);
    EXPECT_GT(reply.body.find("records")->i, 100);
    ASSERT_NE(_labels->GetLabelByName("GO"), nullptr);
    EXPECT_EQ(_labels->GetLabelByName("GO")->address, 0x7800);

    // Imported again: the set is made again, not doubled
    const int64_t count = reply.body.find("labels")->i;
    reply = Run("import-source", {{"path", disk}, {"main", "GSTUNNE4"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("labels")->i, count);

    EXPECT_EQ(Run("import-source", {{"path", disk}, {"main", "NOSUCH"}}).HttpStatus(), 400);
}

TEST_F(SymbolControl_Test, DetectRanksTheCodecs)
{
    const std::string path = Write("detect.sym", "8000 START\n");
    const SymbolReply reply = Run("detect", {{"path", path}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "simple-sym");
    EXPECT_FALSE(reply.body.find("candidates")->items.empty());
}

/// SkoolKit files (zx-reaper's control and skool files) by their extension: blocks and labels show as labels, and the
/// labels go back out as a control file sna2skool.py reads, within the CPU range asked for
TEST_F(SymbolControl_Test, SkoolkitControlAndSkoolFilesRoundTrip)
{
    const std::string ctl = Write("frag.ctl", "b $6A17 Unused code bytes\nB $6A17,7,7\nc $6A1E Leave the maze\n@ $6A1E label=ExitMaze\ni $6A22\n");
    SymbolReply reply = Run("import", {{"path", ctl}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "skoolkit-ctl");
    EXPECT_EQ(reply.body.find("records")->i, 2);
    ASSERT_NE(_labels->GetLabelByName("ExitMaze"), nullptr);
    EXPECT_EQ(_labels->GetLabelByName("ExitMaze")->address, 0x6A1E);
    EXPECT_EQ(_labels->GetLabelByName("ExitMaze")->type, "code");
    EXPECT_EQ(_labels->GetLabelByName("ExitMaze")->comment, "Leave the maze");
    EXPECT_EQ(_labels->GetLabelByName("L6A17")->type, "data");

    const std::string skool = Write("entry.skool", "@start\n@equ=SCREEN=$4000\n\n; Draw it\n@label=Draw\nc$7000 LD HL,$4000 ; screen\n@label=Draw_Loop\n"
                                                   " $7003 INC HL\n $7004 JR $7003\n");
    reply = Run("import", {{"path", skool}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "skoolkit-skool");
    EXPECT_EQ(reply.body.find("records")->i, 3);
    EXPECT_EQ(_labels->GetLabelByName("Draw_Loop")->address, 0x7003);
    EXPECT_EQ(_labels->GetLabelByName("SCREEN")->address, 0x4000);

    // Out as a control file over the game's range: the blocks, their labels, the ignored end; SCREEN outside the range
    const std::string out = Scratch("out.ctl");
    reply = Run("export", {{"path", out}, {"from", "0x6000"}, {"to", "0xFFFF"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("format")->s, "skoolkit-ctl");
    std::ifstream in(out, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("b $6A17 Unused code bytes\nc $6A1E Leave the maze\n@ $6A1E label=ExitMaze\ni $6A22\n"), std::string::npos) << text;
    EXPECT_NE(text.find("c $7000 Draw it\n@ $7000 label=Draw\n@ $7003 label=Draw_Loop\n"), std::string::npos) << text;
    EXPECT_EQ(text.find("L6A17"), std::string::npos) << text;
    EXPECT_EQ(text.find("SCREEN"), std::string::npos) << text;
}

TEST_F(SymbolControl_Test, AliasesShowAsLabels)
{
    // A merge gives a second name for a place as an alias: both names resolve, the first shows at the address
    const std::string first = Write("al1.sym", "8000 MAIN\n");
    const std::string second = Write("al2.sym", "8000 ENTRY\n");
    ASSERT_TRUE(Run("import", {{"path", first}, {"set", "m"}}).Ok());
    const SymbolReply reply = Run("import", {{"path", second}, {"set", "m"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("aliased")->i, 1);
    ASSERT_NE(_labels->GetLabelByName("ENTRY"), nullptr);
    EXPECT_EQ(_labels->GetLabelByName("ENTRY")->address, 0x8000);
    EXPECT_EQ(_labels->GetLabelByZ80Address(0x8000)->name, "MAIN");
    ASSERT_TRUE(_labels->RemoveLabel("ENTRY"));
    EXPECT_EQ(_labels->GetLabelByName("ENTRY"), nullptr);
    EXPECT_NE(_labels->GetLabelByName("MAIN"), nullptr);
}

// One import of the ALASM project on TheLink.trd (~1 s): the default run's only check of a disk project's labels
TEST(SymbolControl_Machine_Test, TheDiskInADriveIsTheSourcesProject)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager->CreateEmulatorWithModel("symbols-source-disk", "PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    ASSERT_TRUE(emulator->LoadDisk(TestPathHelper::GetTestDataPath("machines/pentagon1024sl/TheLink.trd"), 0));
    EmulatorContext* context = emulator->GetContext();
    context->pDebugManager->GetLabelManager()->ClearAllLabels();
    const SymbolReply reply = SymbolControl(context).Execute({"import-source", {{"path", "disk:A/GSTUNNE4.H"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("main")->s, "GSTUNNE4");
    EXPECT_EQ(reply.body.find("set")->s, "source:disk:A/GSTUNNE4");
    EXPECT_EQ(context->pDebugManager->GetLabelManager()->GetLabelByName("GO")->address, 0x7800);
    manager->RemoveEmulator(emulator->GetUUID());
}

TEST(SymbolControl_Machine_Test, AnAssemblersLabelTableInRamImports)
{
    // ALASM 5.09's table, dumped from RAM page 3 after it assembled (unreal-asm testdata/symbols/live)
    const std::filesystem::path live = TestPathHelper::FindProjectRoot() / "core" / "src" / "3rdparty" / "unreal-asm" / "testdata" /
                                       "symbols" / "live";
    std::ifstream in(live / "alasm509-lta-ram3.bin", std::ios::binary);
    const std::vector<uint8_t> dump((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ASSERT_EQ(dump.size(), 0x4000u);
    size_t expected = 0;
    {
        std::ifstream list(live / "alasm509-lta.expected.txt");
        std::string line;
        while (std::getline(list, line))
        {
            std::istringstream fields(line);
            std::string name, value, mark;
            fields >> name >> value >> mark;
            expected += !name.empty() && mark.empty();
        }
    }

    EmulatorManager* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager->CreateEmulatorWithModel("symbols-live", "PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    std::copy(dump.begin(), dump.end(), context->pMemory->RAMPageAddress(3));
    context->pDebugManager->GetLabelManager()->ClearAllLabels();

    SymbolReply reply = SymbolControl(context).Execute({"scan", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const auto& candidates = reply.body.find("candidates")->items;
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(candidates[0].find("scanner")->s, "alasm-table");
    EXPECT_EQ(candidates[0].find("page")->i, 3);
    EXPECT_EQ(candidates[0].find("offset")->i, 0x3D8A);

    reply = SymbolControl(context).Execute({"import-live", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.find("set")->s, "live:alasm-table@ram3:#3D8A");
    EXPECT_EQ(static_cast<size_t>(reply.body.find("records")->i), expected);
    EXPECT_EQ(static_cast<size_t>(reply.body.find("labels")->i), expected);

    EXPECT_EQ(SymbolControl(context).Execute({"import-live", {{"scanner", "xas-table"}}}).HttpStatus(), 404);
    manager->RemoveEmulator(emulator->GetUUID());
}
