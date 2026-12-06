#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "base/featuremanager.h"
#include "common/filehelper.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcontrol.h"
#include "debugger/ttd/ttdrecordingfolders.h"
#include "debugger/ttd/ttdwatches.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

/// The session's watch list (TTD Studio G5, docs/inprogress/2026-12-02-ttd-studio/README.md §7.4, §8): the codec,
/// the `watches` verb's actions and refusals, the list kept in a saved file and appended to a loaded file's sidecar.

namespace
{
std::vector<ttd::TTDWatch> TwoWatches()
{
    ttd::TTDWatch lives;
    lives.name = "lives";
    lives.address = 0x5C3A;
    ttd::TTDWatch score;
    score.name = "score";
    score.space = "ram";
    score.page = 7;
    score.address = 0x1800;
    score.size = 2;
    score.isSigned = true;
    score.format = ttd::TTDWatchFormat::Hex;
    score.view = ttd::TTDWatchView::Graph;
    return {lives, score};
}
}  // namespace

TEST(TTDWatches_Test, TheCodecKeepsEveryField)
{
    const std::vector<ttd::TTDWatch> list = TwoWatches();
    const std::vector<uint8_t> bytes = ttd::EncodeTTDWatches(list);
    std::vector<ttd::TTDWatch> back;
    ASSERT_TRUE(ttd::DecodeTTDWatches(bytes.data(), bytes.size(), back));
    EXPECT_EQ(back, list);
    EXPECT_EQ(list[0].SeriesRange(), "cpu:0x5C3A:1");
    EXPECT_EQ(list[1].SeriesRange(), "ram7:0x1800:2");

    // Cut, or a later version: refused, the caller keeps what it had
    std::vector<ttd::TTDWatch> kept = list;
    EXPECT_FALSE(ttd::DecodeTTDWatches(bytes.data(), bytes.size() - 1, kept));
    std::vector<uint8_t> later = bytes;
    later[0] = 2;
    EXPECT_FALSE(ttd::DecodeTTDWatches(later.data(), later.size(), kept));
    EXPECT_EQ(kept, list);
}

TEST(TTDWatches_Test, ValidationNamesWhatIsWrong)
{
    std::vector<ttd::TTDWatch> list = TwoWatches();
    EXPECT_TRUE(ttd::ValidateTTDWatches(list).empty());
    list[1].name = "lives";
    EXPECT_NE(ttd::ValidateTTDWatches(list).find("unique"), std::string::npos);
    list = TwoWatches();
    list[0].address = 0xFFFF;
    list[0].size = 2;
    EXPECT_NE(ttd::ValidateTTDWatches(list).find("0xFFFF"), std::string::npos);
    list = TwoWatches();
    list[0].page = 3;
    EXPECT_NE(ttd::ValidateTTDWatches(list).find("no page"), std::string::npos);
    list = TwoWatches();
    list[0].name.clear();
    EXPECT_FALSE(ttd::ValidateTTDWatches(list).empty());
    list.assign(ttd::kTTDMaxWatches + 1, TwoWatches()[0]);
    for (size_t i = 0; i < list.size(); ++i)
        list[i].name = "w" + std::to_string(i);
    EXPECT_NE(ttd::ValidateTTDWatches(list).find("at most"), std::string::npos);
}

/// Runtime justification: each test records 20 frames of a standing Pentagon (~0.1 s); the file tests save and load
/// that history a few times
class TTDWatches_Session_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    ttd::TimeTravelController* _ttd = nullptr;

    void SetUp() override
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _ttd = _context->pTimeTravelController;
        FeatureManager* features = _emulator->GetFeatureManager();
        features->setFeature(Features::kDebugMode, true);
        features->setFeature(Features::kTimeTravel, true);
        _context->pMemory->UpdateFeatureCache();
        _emulator->RunNFrames(2);
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    ttd::TTDReply Run(std::map<std::string, std::string> options)
    {
        return ttd::TTDControl(_context).Execute({"watches", std::move(options)});
    }

    ttd::TTDReply Verb(const std::string& verb, std::map<std::string, std::string> options)
    {
        return ttd::TTDControl(_context).Execute({verb, std::move(options)});
    }

    std::vector<std::string> Names() const
    {
        std::vector<std::string> names;
        for (const ttd::TTDWatch& w : _ttd->Watches())
            names.push_back(w.name);
        return names;
    }

    void Record()
    {
        ASSERT_TRUE(_ttd->StartRecording());
        _emulator->RunNFrames(20);
        _ttd->StopRecording();
    }

    static std::string FreshFile(const std::string& tag)
    {
        const std::string file = TestPathHelper::GetUniqueTestScratchPath(tag) + ".ttd";
        std::error_code ec;
        std::filesystem::remove(FileHelper::ToFsPath(file), ec);
        std::filesystem::remove_all(FileHelper::ToFsPath(file + ttd::kBranchMetaSuffix), ec);
        return file;
    }

    static std::vector<uint8_t> ReadBytes(const std::string& path)
    {
        std::ifstream in(FileHelper::ToFsPath(path), std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

TEST_F(TTDWatches_Session_Test, TheVerbEditsTheListInItsOrder)
{
    const uint64_t revision = _ttd->PublishedWatches().revision;
    ttd::TTDReply r = Run({{"action", "list"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(r.body.find("count")->i, 0);
    EXPECT_EQ(r.body.find("max")->i, 16);

    r = Run({{"action", "add"}, {"name", "lives"}, {"address", "#5C3A"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_TRUE(r.created);
    r = Run({{"action", "add"}, {"name", "score"}, {"space", "ram7"}, {"address", "0x1800"}, {"size", "2"},
             {"format", "hex"}, {"view", "graph"}, {"position", "0"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(Names(), (std::vector<std::string>{"score", "lives"}));
    const StateNode& score = r.body.find("watches")->items[0];
    EXPECT_EQ(score.find("space")->s, "ram");
    EXPECT_EQ(score.find("page")->i, 7);
    EXPECT_EQ(score.find("range")->s, "ram7:0x1800:2");
    EXPECT_EQ(score.find("view")->s, "graph");
    EXPECT_GT(_ttd->PublishedWatches().revision, revision);
    EXPECT_EQ(_ttd->PublishedWatches().count, 2u);

    r = Run({{"action", "update"}, {"name", "lives"}, {"new_name", "men"}, {"signed", "true"}, {"format", "bin"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(_ttd->Watches()[1].name, "men");
    EXPECT_TRUE(_ttd->Watches()[1].isSigned);
    EXPECT_EQ(_ttd->Watches()[1].format, ttd::TTDWatchFormat::Bin);
    ASSERT_TRUE(Run({{"action", "move"}, {"name", "men"}, {"position", "0"}}).Ok());
    EXPECT_EQ(Names(), (std::vector<std::string>{"men", "score"}));

    // An unchanged list does not move the revision
    const uint64_t before = _ttd->PublishedWatches().revision;
    ASSERT_TRUE(Run({{"action", "move"}, {"name", "men"}, {"position", "0"}}).Ok());
    EXPECT_EQ(_ttd->PublishedWatches().revision, before);

    ASSERT_TRUE(Run({{"action", "remove"}, {"name", "score"}}).Ok());
    EXPECT_EQ(Names(), (std::vector<std::string>{"men"}));
    r = Run({{"action", "set"},
             {"list", R"([{"name":"a","address":"0x4000"},{"name":"b","space":"ram","page":5,"address":16,"size":2}])"}});
    ASSERT_TRUE(r.Ok()) << r.message;
    EXPECT_EQ(Names(), (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(_ttd->Watches()[1].page, 5);
    ASSERT_TRUE(Run({{"action", "clear"}}).Ok());
    EXPECT_TRUE(_ttd->Watches().empty());
}

TEST_F(TTDWatches_Session_Test, TheVerbRefusesWithAReason)
{
    ASSERT_TRUE(Run({{"action", "add"}, {"name", "lives"}, {"address", "0x5C3A"}}).Ok());
    EXPECT_EQ(Run({{"action", "add"}, {"name", "lives"}, {"address", "1"}}).error, ttd::TTDControlError::Conflict);
    EXPECT_EQ(Run({{"action", "remove"}, {"name", "none"}}).error, ttd::TTDControlError::NotFound);
    EXPECT_EQ(Run({{"action", "add"}, {"name", "x"}, {"address", "1"}, {"size", "3"}}).error,
              ttd::TTDControlError::BadRequest);
    EXPECT_EQ(Run({{"action", "add"}, {"name", "x"}, {"address", "0xFFFF"}, {"size", "2"}}).error,
              ttd::TTDControlError::BadRequest);
    EXPECT_EQ(Run({{"action", "add"}, {"name", "x"}}).error, ttd::TTDControlError::BadRequest);
    EXPECT_EQ(Run({{"action", "move"}, {"name", "lives"}}).error, ttd::TTDControlError::BadRequest);
    EXPECT_EQ(Run({{"action", "set"}, {"list", "{}"}}).error, ttd::TTDControlError::BadRequest);
    EXPECT_EQ(Run({{"action", "dance"}}).error, ttd::TTDControlError::BadRequest);
    for (int i = 1; i < 16; ++i)
        ASSERT_TRUE(Run({{"action", "add"}, {"name", "w" + std::to_string(i)}, {"address", std::to_string(i)}}).Ok());
    const ttd::TTDReply full = Run({{"action", "add"}, {"name", "w16"}, {"address", "16"}});
    EXPECT_EQ(full.error, ttd::TTDControlError::Conflict);
    EXPECT_NE(full.message.find("at most 16"), std::string::npos) << full.message;
    EXPECT_EQ(_ttd->Watches().size(), 16u);
}

/// A saved file holds the list (its holder stream); a load makes it the list, a file without one empties it
TEST_F(TTDWatches_Session_Test, ASavedFileKeepsTheList)
{
    Record();
    const std::string bare = FreshFile("watches-none");
    ASSERT_TRUE(Verb("dump", {{"path", bare}}).Ok());
    ASSERT_TRUE(Run({{"action", "set"},
                     {"list", R"([{"name":"lives","address":"0x5C3A"},{"name":"score","space":"ram7","address":"0x1800","size":2}])"}})
                    .Ok());
    const std::string file = FreshFile("watches-saved");
    ASSERT_TRUE(Verb("dump", {{"path", file}}).Ok());
    ASSERT_TRUE(Run({{"action", "clear"}}).Ok());   // no file loaded: kept nowhere
    const uint64_t revision = _ttd->PublishedWatches().revision;

    ASSERT_TRUE(Verb("load", {{"path", file}}).Ok());
    EXPECT_EQ(Names(), (std::vector<std::string>{"lives", "score"}));
    EXPECT_EQ(_ttd->Watches()[1].SeriesRange(), "ram7:0x1800:2");
    EXPECT_GT(_ttd->PublishedWatches().revision, revision);
    EXPECT_FALSE(std::filesystem::exists(FileHelper::ToFsPath(file + ttd::kBranchMetaSuffix))) << "no edit, no sidecar";

    // Another recording's file without a list: the list is that file's (none)
    ASSERT_TRUE(Verb("load", {{"path", bare}}).Ok());
    EXPECT_TRUE(_ttd->Watches().empty());
}

/// An edit of a loaded file's list is appended to its sidecar at once (the .ttd is never written) and read back by
/// the next load, after the file's own list; the branch edits in the same sidecar still apply
TEST_F(TTDWatches_Session_Test, EditsOfALoadedFileGoToItsSidecar)
{
    Record();
    ASSERT_TRUE(Run({{"action", "add"}, {"name", "saved"}, {"address", "0x8000"}}).Ok());
    const std::string file = FreshFile("watches-sidecar");
    ASSERT_TRUE(Verb("dump", {{"path", file}}).Ok());
    ASSERT_TRUE(Verb("load", {{"path", file}}).Ok());
    const std::vector<uint8_t> saved = ReadBytes(file);
    const std::string sidecar = file + ttd::kBranchMetaSuffix;

    ASSERT_TRUE(Run({{"action", "add"}, {"name", "added"}, {"address", "0x9000"}, {"view", "graph"}}).Ok());
    ASSERT_TRUE(Verb("branch-update", {{"branch", "trunk"}, {"name", "main"}}).Ok());
    ASSERT_TRUE(Run({{"action", "move"}, {"name", "added"}, {"position", "0"}}).Ok());
    std::vector<std::vector<uint8_t>> records;
    std::string error;
    ASSERT_TRUE(ttd::TTDBranchMetaFile::Read(sidecar, records, error)) << error;
    EXPECT_EQ(records.size(), 3u) << "one record per edit";

    ASSERT_TRUE(Verb("load", {{"path", file}}).Ok());
    EXPECT_EQ(Names(), (std::vector<std::string>{"added", "saved"}));
    EXPECT_EQ(_ttd->Watches()[0].view, ttd::TTDWatchView::Graph);
    EXPECT_EQ(_ttd->Branches().Trunk().meta.name, "main");
    EXPECT_EQ(ReadBytes(file), saved) << "the .ttd file is never written";

    // A cleared list is kept too: the next load has none
    ASSERT_TRUE(Run({{"action", "clear"}}).Ok());
    ASSERT_TRUE(Verb("load", {{"path", file}}).Ok());
    EXPECT_TRUE(_ttd->Watches().empty());
}
