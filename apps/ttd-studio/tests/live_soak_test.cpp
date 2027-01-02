// The soak: the whole studio window over the branched session tools/verification/ttd-studio/live_acceptance.py
// records (--soak SECONDS), driven for that long through what a person does: seeks across the branches, plays forward
// and back at shuttle speeds, zooms and fits, folds and opens the blocks, adds and removes a watch, searches, asks why.
// Every 10 s it prints the process's resident memory, the heap in use, the thumbnail cache and the timeline's repaint
// time, so a leak (the heap climbing cycle after cycle) or a slowdown shows as a trend. Skipped unless
// UNREAL_STUDIO_LIVE_URL and UNREAL_STUDIO_SOAK_S are set; run it under ASan / valgrind to check the teardown too.
#include "livesupport.h"
#include "../src/mainwindow.h"  // by path: unreal-qt has a mainwindow.h on this target's include path too
#include "model/causechain.h"
#include "model/finder.h"
#include "model/session.h"
#include "model/thumbnails.h"
#include "model/watches.h"
#include "widgets/timelineview.h"

#include <QElapsedTimer>
#include <QImage>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define STUDIO_SOAK_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define STUDIO_SOAK_ASAN 1
#endif

#if defined(STUDIO_SOAK_ASAN)
// The sanitizer runtime's count (gcc ships no header for it)
extern "C" std::size_t __sanitizer_get_current_allocated_bytes();
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#include <string>
#endif

namespace studio
{
namespace
{
using live::kWaitMs;

/// Resident memory of the process in bytes (macOS: the footprint Activity Monitor shows); 0 where not known
std::uint64_t ResidentBytes()
{
#if defined(__APPLE__)
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
        return info.phys_footprint;
    return 0;
#elif defined(__linux__)
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line))
        if (line.rfind("VmRSS:", 0) == 0)
            return std::stoull(line.substr(6)) * 1024;
    return 0;
#else
    return 0;
#endif
}

/// Bytes the program holds on the heap (what a leak grows); 0 where not known
std::uint64_t HeapBytes()
{
#if defined(STUDIO_SOAK_ASAN)
    return __sanitizer_get_current_allocated_bytes();
#elif defined(__APPLE__)
    return mstats().bytes_used;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 33)
    const struct mallinfo2 info = mallinfo2();
    return info.uordblks + info.hblkhd;
#else
    return 0;
#endif
}

double Mb(std::uint64_t bytes)
{
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

/// A repeatable sequence of choices (the same soak every run)
struct Dice
{
    std::uint32_t state = 12345;
    int Roll(int n)
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 8) % static_cast<std::uint32_t>(n));
    }
};

struct Sample
{
    double seconds = 0;
    std::uint64_t resident = 0;
    std::uint64_t heap = 0;
    int thumbnails = 0;
    double paintMs = 0;
    int cycles = 0;
};

TEST(TtdStudioLiveSoak, TheStudioHoldsItsMemoryAndSpeedOverALongSession)
{
    if (live::Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    const int seconds = live::Env("UNREAL_STUDIO_SOAK_S").toInt();
    if (seconds <= 0)
        GTEST_SKIP() << "UNREAL_STUDIO_SOAK_S not set (live_acceptance.py --soak SECONDS)";

    StudioOptions options;
    options.url = live::Env("UNREAL_STUDIO_LIVE_URL");
    options.instance = live::Env("UNREAL_STUDIO_LIVE_INSTANCE");
    options.guiControl = false;
    auto window = std::make_unique<MainWindow>(options);
    window->resize(2560, 1400);
    window->show();
    Session& session = window->GetSession();
    TimelineView* view = window->findChild<TimelineView*>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(QTest::qWaitFor([&] { return session.Attached() && session.GetPosition().valid; }, kWaitMs));
    ASSERT_TRUE(QTest::qWaitFor([&] { return session.Branches().size() >= 4; }, kWaitMs)) << "the script's branches";
    view->SetExpanded(true);
    const TimelineView::Block blocks[] = {TimelineView::Block::Input, TimelineView::Block::Phases,
                                          TimelineView::Block::Counters, TimelineView::Block::Memory,
                                          TimelineView::Block::Watches, TimelineView::Block::Find};
    for (const TimelineView::Block block : blocks)
    {
        view->SetBlockShown(block, true);
        view->SetBlockFolded(block, false);
    }

    const auto settle = [&](qint64 frame) {
        return QTest::qWaitFor(
            [&] { return session.GetPosition().frame == frame && session.TargetFrame() == frame; }, kWaitMs);
    };
    const auto seekInside = [&](Dice& dice) {
        const Position& p = session.GetPosition();
        const qint64 span = std::max<qint64>(1, p.end - p.first);
        const qint64 frame = p.first + static_cast<qint64>(dice.Roll(1000)) * span / 1000;
        session.SeekExact(frame, 0);
        return settle(frame);
    };
    const auto paintMs = [&] {
        QImage image(view->size(), QImage::Format_ARGB32_Premultiplied);
        std::vector<double> ms;
        for (int i = 0; i < 9; ++i)
        {
            QElapsedTimer t;
            t.start();
            view->render(&image);
            ms.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }
        std::sort(ms.begin(), ms.end());
        return ms[ms.size() / 2];
    };

    Dice dice;
    Finder& finder = window->GetFinder();
    CauseChain& why = window->GetCauseChain();
    Watches& watches = window->GetWatches();
    const QString watchName = QStringLiteral("soak");
    std::vector<Sample> samples;
    QElapsedTimer clock;
    clock.start();
    qint64 nextSample = 0;
    int cycles = 0;
    int stuck = 0;
    int refused = 0;       // a switch the emulator refused (the error line says why)
    qint64 slowest = 0;    // the longest wait for a seek or a switch to arrive, ms
    while (clock.elapsed() < static_cast<qint64>(seconds) * 1000)
    {
        // A branch now and then, else a seek in the one shown
        if (cycles % 5 == 4 && !session.Branches().isEmpty())  // empty for a moment while the table is read again
        {
            const QVector<Branch>& branches = session.Branches();
            const Branch& b = branches[dice.Roll(static_cast<int>(branches.size()))];
            // The flag outlives this pass: a late answer still sets it (the callback runs on success only)
            const auto switched = std::make_shared<bool>(false);
            QElapsedTimer waited;
            waited.start();
            session.SwitchBranch(b.id, -1, [switched] { *switched = true; });
            if (!QTest::qWaitFor([&] { return *switched || !session.LastError().isEmpty(); }, kWaitMs))
                ++stuck;
            else if (!*switched)
                ++refused;
            slowest = std::max(slowest, waited.elapsed());
        }
        else
        {
            QElapsedTimer waited;
            waited.start();
            if (!seekInside(dice))
                ++stuck;
            slowest = std::max(slowest, waited.elapsed());
        }

        // Play at a shuttle speed, then stop
        static const int kSpeeds[] = {1, 4, 16, -1, -4, -16};
        session.SetSpeed(kSpeeds[dice.Roll(6)]);
        QTest::qWait(300);
        session.SetSpeed(0);
        session.Pause();
        if (!QTest::qWaitFor([&] { return session.TargetFrame() == session.GetPosition().frame; }, kWaitMs))
            ++stuck;

        // The view: zoom, fit, fold, collapse
        static const double kZooms[] = {0.25, 0.5, 2.0, 4.0};
        view->ZoomBy(kZooms[dice.Roll(4)]);
        if (cycles % 4 == 3)
            view->FitAll();
        const TimelineView::Block block = blocks[dice.Roll(6)];
        view->SetBlockFolded(block, !view->BlockFolded(block));
        if (cycles % 7 == 6)
            view->SetExpanded(!view->Expanded());

        // A watch added on even cycles, removed on odd ones
        if (watches.Find(watchName) < 0)
        {
            WatchDef def;
            def.name = watchName;
            def.address = 0x9002;
            watches.Add(def);
        }
        else
            watches.Remove(watchName);

        // Find every change of the counter, then close the bar; why the lives byte is what it is
        if (cycles % 6 == 2)
        {
            FindQuery query;
            query.addr = QStringLiteral("#9002");
            finder.Find(query, Finder::Mode::All);
            QTest::qWait(500);
            finder.Stop();
            finder.Clear();
        }
        if (cycles % 6 == 5)
        {
            WhyTarget target;
            target.addr = 0x9000;
            why.Ask(target);
            QTest::qWait(500);
            why.Clear();
        }

        window->repaint();
        QTest::qWait(100);
        ++cycles;
        if (clock.elapsed() >= nextSample)
        {
            Sample s;
            s.seconds = static_cast<double>(clock.elapsed()) / 1000.0;
            s.resident = ResidentBytes();
            s.heap = HeapBytes();
            s.thumbnails = window->GetThumbnails().Cached();
            s.paintMs = paintMs();
            s.cycles = cycles;
            samples.push_back(s);
            std::printf("soak %6.0f s: resident %7.1f MB, heap %7.1f MB, thumbnails %4d, repaint %6.2f ms, %d cycles, "
                        "%d stuck%s%s%s\n",
                        s.seconds, Mb(s.resident), Mb(s.heap), s.thumbnails, s.paintMs, s.cycles, stuck,
                        session.Attached() ? "" : ", detached", session.LastError().isEmpty() ? "" : ", error: ",
                        qPrintable(session.LastError()));
            std::fflush(stdout);
            nextSample += 10000;
        }
    }
    session.SetSpeed(0);
    session.Pause();
    EXPECT_TRUE(session.Attached());
    std::printf("soak: the slowest seek or switch arrived in %lld ms; %d refused (%s)\n", static_cast<long long>(slowest),
                refused, qPrintable(session.LastError()));
    EXPECT_EQ(stuck, 0) << "moves that did not settle in " << kWaitMs << " ms";

    // A leak climbs with the cycles: the heap's low point in the last quarter against the second quarter's (the
    // caches are full by then); the first quarter is the warm-up
    ASSERT_GE(samples.size(), 8u) << "at least 80 s of soak to judge a trend";
    const size_t q = samples.size() / 4;
    const auto low = [&](size_t from, size_t to) {
        std::uint64_t m = UINT64_MAX;
        for (size_t i = from; i < to; ++i)
            m = std::min(m, samples[i].heap);
        return m;
    };
    const std::uint64_t early = low(q, 2 * q);
    const std::uint64_t late = low(samples.size() - q, samples.size());
    std::uint64_t peak = 0;
    for (const Sample& s : samples)
        peak = std::max(peak, s.resident);
    std::printf("soak: %d cycles, heap low %.1f MB (2nd quarter) -> %.1f MB (last quarter), resident peak %.1f MB, "
                "repaint %.2f -> %.2f ms\n",
                cycles, Mb(early), Mb(late), Mb(peak), samples[q].paintMs, samples.back().paintMs);
    if (early > 0)
    {
        EXPECT_LT(late, early + early / 4 + 16u * 1024u * 1024u) << "the heap keeps growing: a leak";
    }

    // Closing the window frees what it holds (ASan / valgrind report what is left at exit)
    window.reset();
    QTest::qWait(200);
    std::printf("soak: closed, resident %.1f MB, heap %.1f MB\n", Mb(ResidentBytes()), Mb(HeapBytes()));
}

}  // namespace
}  // namespace studio
