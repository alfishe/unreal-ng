// The TTD replay check over the benchmark matrix's recordings (docs/inprogress/2026-11-05-ttd-replay-check/README.md):
// every model at idle, the Pentagon's game, demos, music, disk and sound card uploads, the turbo configurations and
// the peripheral sets. Each recorded frame is replayed from its checkpoint and compared with the next checkpoint,
// in the machine that recorded and again after the session went through a file into a fresh machine.
//
// The ROM boots alone (TTDReplayCheckModels_Test) missed what a hand-run sweep over longer recordings found on
// 2026-11-29 (b4168c10d: the Profi turbo clock, the Next frame family, the Profi Covox, TurboSound under the ATM
// turbo); this keeps that sweep repeatable. Its first run found two more: the TSFM's chips behind the CPU at a
// recording's first checkpoint (a Scorpion turbo switched off just before it), and nothing here (the harness) put the
// disk back in the drive of the machine a session loads into. The quick tier checks the active workloads over a few
// frames and the turbo set-ups; the long tier (UNREAL_LONG_TESTS=1) every case of the full matrix and the Next over
// their whole recordings.
//
// Across hosts and compilers (a recording must replay the same everywhere): UNREAL_TTD_REPLAY_SWEEP_KEEP=<dir> keeps
// each case's session file there; UNREAL_TTD_REPLAY_SWEEP_FROM=<dir> on another host checks those files instead of
// recording (every case, the files decide the length; a case without a file fails).

#include <gtest/gtest.h>

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "debugger/ttd/bench/ttdbench.h"

namespace
{

std::vector<ttd::bench::Case> SweepCases()
{
    std::vector<ttd::bench::Case> cases;
    std::set<std::string> names;
    for (const char* set : {"full", "heavy", "turbo"})
        for (const ttd::bench::Case& c : ttd::bench::Matrix(set))
            if (names.insert(c.Name()).second)
                cases.push_back(c);
    return cases;
}

std::string TestName(const ttd::bench::Case& c)
{
    std::string name = c.Name();
    for (char& ch : name)
        if (!std::isalnum(static_cast<unsigned char>(ch)))
            ch = '_';
    return name;
}

class TTDReplayCheckSweep_Test : public ::testing::TestWithParam<ttd::bench::Case>
{
};

std::string Env(const char* name)
{
    const char* value = std::getenv(name);
    return value ? value : "";
}

TEST_P(TTDReplayCheckSweep_Test, EveryFrameReplaysAsRecorded)
{
    const ttd::bench::Case& c = GetParam();
    const std::string from = Env("UNREAL_TTD_REPLAY_SWEEP_FROM");
    if (!from.empty())
    {
        const std::string file = from + "/" + ttd::bench::ReplayCheckFileName(c);
        ASSERT_TRUE(std::filesystem::exists(file)) << "no session " << file;
        ttd::bench::Options options;
        options.resolveTestData = [](const std::string& relative) { return TestPathHelper::GetTestDataPath(relative); };
        const ttd::bench::ReplayCheckOutcome r = ttd::bench::ReplayCheckFile(c, file, options);
        ASSERT_TRUE(r.ok) << c.Name() << ": " << r.error;
        EXPECT_GT(r.checked, 0u) << c.Name();
        EXPECT_EQ(r.diverged, 0u) << c.Name() << " (recorded elsewhere)\n" << r.report;
        return;
    }

    // Quick tier: the active workloads and the idle machines whose set-up switches the turbo just before the
    // recording starts (its first checkpoint then falls inside a frame), a few frames each
    const bool full = TestTier::Long();
    if (!full && c.workload.name == "idle" && c.config.setup.empty())
        GTEST_SKIP() << "idle recordings run in the long tier (UNREAL_LONG_TESTS=1); ROM boots: TTDReplayCheckModels_Test";

    ttd::bench::Options options;
    options.framesOverride = full ? 0 : (c.workload.name == "idle" ? 3 : 20);
    options.resolveTestData = [](const std::string& relative) { return TestPathHelper::GetTestDataPath(relative); };
    const std::filesystem::path dir = TestPathHelper::GetUniqueTestScratchPath("ttdreplaychecksweep");
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    options.scratchDir = dir.string();
    options.keepSessionDir = Env("UNREAL_TTD_REPLAY_SWEEP_KEEP");

    const ttd::bench::ReplayCheckOutcome r = ttd::bench::ReplayCheckCase(c, options);
    std::filesystem::remove_all(dir, ec);
    ASSERT_TRUE(r.ok) << c.Name() << ": " << r.error;
    EXPECT_GT(r.checked, 0u) << c.Name();
    EXPECT_EQ(r.diverged, 0u) << c.Name() << "\n" << r.report;
    RecordProperty("checkpoints", static_cast<int>(r.checkpoints));
    RecordProperty("checked", static_cast<int>(r.checked));
}

/// A replay takes its sector reads from the recording, not from the medium in the drive: a ZX Next session loaded
/// with a copy of its folder card whose files carry other dates (the card's FAT holds them, so other sectors) replays
/// as recorded. Until 2026-11-30 a replay bound the media journal only when playback was already on, so it read the
/// live card: a session from another checkout diverged at the boot's first card read after a checkpoint (f249)
TEST(TTDReplayCheckSweepMedia_Test, ANextSessionReplaysItsRecordedCardReads)
{
    // Three ZX Next machines with their firmware boot: about 1.1 s
    if (!TestTier::Long())
        GTEST_SKIP() << "long tier (UNREAL_LONG_TESTS=1)";
    ttd::bench::Case next;
    for (const ttd::bench::Case& c : ttd::bench::Matrix("heavy"))
        if (c.Name() == "NEXT/idle")
            next = c;
    ASSERT_EQ(next.Name(), "NEXT/idle");
    next.workload.settleFrames = 240;  // the boot reads its card in frame 249: record from 240

    const std::filesystem::path dir = TestPathHelper::GetUniqueTestScratchPath("ttdreplaycheckmedia");
    std::error_code ec;
    std::filesystem::create_directories(dir / "sessions", ec);
    ttd::bench::Options options;
    options.framesOverride = 12;
    options.resolveTestData = [](const std::string& relative) { return TestPathHelper::GetTestDataPath(relative); };
    options.scratchDir = dir.string();
    options.keepSessionDir = (dir / "sessions").string();
    const ttd::bench::ReplayCheckOutcome recorded = ttd::bench::ReplayCheckCase(next, options);
    ASSERT_TRUE(recorded.ok) << recorded.error;
    ASSERT_EQ(recorded.diverged, 0u) << recorded.report;

    // The same card with every file five years older
    const std::filesystem::path card = dir / "card";
    std::filesystem::copy(TestPathHelper::GetTestDataPath("machines/zxnext/card"), card,
                          std::filesystem::copy_options::recursive, ec);
    ASSERT_FALSE(ec) << ec.message();
    for (const auto& entry : std::filesystem::recursive_directory_iterator(card))
        if (entry.is_regular_file())
            std::filesystem::last_write_time(entry.path(),
                                             entry.last_write_time() - std::chrono::hours(24 * 365 * 5));
    ttd::bench::Case older = next;
    older.config.nextSdCard = card.string();
    const ttd::bench::ReplayCheckOutcome r =
        ttd::bench::ReplayCheckFile(older, (dir / "sessions" / ttd::bench::ReplayCheckFileName(next)).string(), options);
    std::filesystem::remove_all(dir, ec);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_GT(r.checked, 10u);
    EXPECT_EQ(r.diverged, 0u) << r.report;
}

INSTANTIATE_TEST_SUITE_P(Matrix, TTDReplayCheckSweep_Test, ::testing::ValuesIn(SweepCases()),
                         [](const ::testing::TestParamInfo<ttd::bench::Case>& info) { return TestName(info.param); });

}  // namespace
