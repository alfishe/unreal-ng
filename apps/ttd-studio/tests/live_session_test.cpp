// Live acceptance (plan docs/inprogress/2026-12-02-ttd-studio §1; A1, A8, A3, A2) and the repaint measure (R7a)
// against the branched session tools/verification/ttd-studio/live_acceptance.py records: a trunk of about 50,000
// frames, a branch forked from it, a branch forked from that one and another from the trunk, the machine paused at the
// trunk's end. The studio's own models and timeline over a real WebSocket, compared with the verbs asked directly.
// Skipped unless UNREAL_STUDIO_LIVE_URL is set. The order matters: A2 records on, so it runs last.
#include "livesupport.h"
#include "model/activity.h"
#include "model/branches.h"
#include "model/memorymap.h"
#include "model/thumbnails.h"
#include "model/watches.h"
#include "widgets/timelineview.h"

#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QTimer>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace studio
{
namespace
{
using live::kWaitMs;

/// The timeline as the main window builds it, over the counting connection
struct Window : live::LiveBase
{
    Thumbnails thumbnails{session, connection};
    Activity activity{session, connection};
    MemoryMap memory{session, connection};
    Watches watches{session, connection};
    TimelineView view{session, &thumbnails, &activity};

    Window()
    {
        view.SetMemoryMap(&memory);
        view.SetWatches(&watches);
    }

    /// The branch table read and as long as the verb's
    bool BranchesRead(int least)
    {
        return QTest::qWaitFor([&] { return session.Branches().size() >= least; }, kWaitMs);
    }
};

/// The machine's position by the verb (frame, state)
QJsonObject VerbPosition(live::LiveBase& live)
{
    return live.Call(QStringLiteral("GET"), QStringLiteral("ttd/position")).toObject();
}

/// The longest stall of the event loop while `run` waits `ms` (a 1 ms timer's longest gap)
struct StallMeter
{
    QTimer tick;
    QElapsedTimer clock;
    qint64 last = 0;
    qint64 worst = 0;

    StallMeter()
    {
        tick.setInterval(1);
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, [this] {
            const qint64 now = clock.nsecsElapsed();
            worst = std::max(worst, now - last);
            last = now;
        });
    }
    void Start()
    {
        clock.start();
        last = 0;
        worst = 0;
        tick.start();
    }
    double WorstMs()
    {
        tick.stop();
        return worst / 1e6;
    }
};
}  // namespace

// A1: the lanes are the verb's branches (the trunk and every fork, fork frames and lengths), and the playhead
// follows the machine moved by another client within one position event
TEST(TtdStudioLiveSession, A1TheLanesAreTheBranchesAndThePlayheadFollows)
{
    if (live::Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set (tools/verification/ttd-studio/live_acceptance.py runs it)";
    live::LiveBase live;
    ASSERT_TRUE(live.Ready());
    const QVector<Branch> verb = ParseBranches(live.Call(QStringLiteral("GET"), QStringLiteral("ttd/branches?scope=all&limit=1000")));
    ASSERT_GE(verb.size(), 4) << "the script's trunk and three forks";
    ASSERT_TRUE(QTest::qWaitFor([&] { return live.session.Branches().size() == verb.size(); }, kWaitMs));
    const QVector<Branch>& shown = live.session.Branches();
    const QVector<Lane>& lanes = live.session.Lanes();
    ASSERT_EQ(lanes.size(), verb.size()) << "a lane per branch";
    int trunks = 0;
    for (const Branch& b : verb)
    {
        const auto it = std::find_if(shown.begin(), shown.end(), [&](const Branch& s) { return s.id == b.id; });
        ASSERT_TRUE(it != shown.end()) << "branch " << b.id;
        EXPECT_EQ(it->parent, b.parent) << "branch " << b.id;
        EXPECT_EQ(it->forkFrame, b.forkFrame) << "branch " << b.id;
        EXPECT_EQ(it->endFrame, b.endFrame) << "branch " << b.id;
        EXPECT_EQ(it->length, b.length) << "branch " << b.id;
        const int index = static_cast<int>(it - shown.begin());
        const auto lane = std::find_if(lanes.begin(), lanes.end(), [&](const Lane& l) { return l.branch == index; });
        ASSERT_TRUE(lane != lanes.end()) << "branch " << b.id << " has a lane";
        if (b.parent < 0)
        {
            ++trunks;
            EXPECT_EQ(lane->depth, 0);
            EXPECT_EQ(lane->start, live.session.GetPosition().first);
        }
        else
        {
            EXPECT_GT(lane->depth, 0) << "branch " << b.id;
            EXPECT_EQ(lane->start, b.forkFrame) << "branch " << b.id << " drawn from its fork";
        }
        EXPECT_EQ(lane->end, b.endFrame) << "branch " << b.id << " drawn to its end";
    }
    EXPECT_EQ(trunks, 1);

    // Another client moves the machine (a direct seek past the session): the next position event brings the playhead
    for (const qint64 frame : {qint64(1000), qint64(30000), qint64(12345)})
    {
        int status = 0;
        live.Call(QStringLiteral("POST"), QStringLiteral("ttd/seek"), QJsonObject{{"frame", frame}, {"tinframe", 0}}, &status);
        ASSERT_EQ(status, 200);
        const int events = live.connection.positionEvents;
        ASSERT_TRUE(QTest::qWaitFor([&] { return live.session.GetPosition().frame == frame; }, kWaitMs)) << live.Where();
        EXPECT_LE(live.connection.positionEvents - events, 1) << "within one position event of the seek's answer";
    }
}

// A8: a new (collapsed) window asks for nothing of the blocks: only what attaching reads and the filmstrip's
// pictures; expanded, the shown blocks ask; a hidden block asks nothing; the counters are the timeline verb's buckets
TEST(TtdStudioLiveSession, A8CollapsedAsksNoBlocksAndTheCountersAreTheVerbsBuckets)
{
    if (live::Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    Window w;
    w.view.SetExpanded(false);
    w.view.resize(1600, 360);
    w.view.show();
    ASSERT_TRUE(w.Ready());
    ASSERT_TRUE(w.BranchesRead(4));
    w.view.FitAll();
    QTest::qWait(1500);  // what a new window asks settles (the filmstrip fills, one picture at a time)

    // What a collapsed window asked: attaching (instances, position, branches, marks, input holds, barriers, the
    // watch list) and the filmstrip; none of the blocks' verbs
    QStringList routes;
    for (const QString& call : w.connection.calls)
        routes.append(call.section(QLatin1Char(' '), 1).section(QLatin1Char('?'), 0, 0));
    routes.removeDuplicates();
    std::printf("A8 collapsed: %lld calls, routes: %s\n", static_cast<long long>(w.connection.calls.size()),
                routes.join(QStringLiteral(", ")).toUtf8().constData());
    for (const QString& block : {QStringLiteral("ttd/timeline"), QStringLiteral("ttd/activity"),
                                 QStringLiteral("ttd/memory-series"), QStringLiteral("ttd/find-event"),
                                 QStringLiteral("ttd/cause-chain")})
        EXPECT_EQ(w.connection.Count(block), 0) << block.toStdString() << " asked while collapsed";
    EXPECT_GT(w.connection.Count(QStringLiteral("ttd/screen-at")), 0) << "the filmstrip's pictures";
    EXPECT_GT(w.connection.Count(QStringLiteral("ttd/branches")), 0) << "the branch table";
    const QStringList attachReads{"ttd/position", "ttd/branches", "ttd/bookmarks", "ttd/inputs", "ttd/markers",
                                  "ttd/watches", "ttd/screen-at"};
    for (const QString& route : routes)
    {
        const bool allowed = !route.startsWith(QLatin1String("ttd/")) || attachReads.contains(route.section(QLatin1Char('/'), 0, 1));
        EXPECT_TRUE(allowed) << route.toStdString() << ": not an attach read nor the filmstrip";
    }

    // Expanded with the Counters block: its window asked; the bars are the buckets the verb gives for that window
    w.view.SetBlockShown(TimelineView::Block::Counters, true);
    w.view.SetBlockFolded(TimelineView::Block::Counters, false);
    const int before = static_cast<int>(w.connection.calls.size());
    w.view.SetExpanded(true);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !w.activity.BucketAnswer().buckets.isEmpty() && !w.activity.Busy(); }, kWaitMs))
        << w.activity.Waiting().toStdString();
    QString asked;
    for (int i = before; i < w.connection.calls.size(); ++i)
        if (w.connection.calls[i].contains(QLatin1String("ttd/timeline?")))
            asked = w.connection.calls[i].section(QLatin1Char(' '), 1);
    ASSERT_FALSE(asked.isEmpty());
    const TimelineAnswer verb = ParseTimeline(w.Call(QStringLiteral("GET"), asked));
    const TimelineAnswer& shown = w.activity.BucketAnswer();
    ASSERT_EQ(shown.buckets.size(), verb.buckets.size()) << asked.toStdString();
    for (int i = 0; i < verb.buckets.size(); ++i)
    {
        EXPECT_EQ(shown.buckets[i].from, verb.buckets[i].from) << i;
        EXPECT_EQ(shown.buckets[i].to, verb.buckets[i].to) << i;
        EXPECT_EQ(shown.buckets[i].values, verb.buckets[i].values) << "bucket " << i;
    }
    EXPECT_FALSE(w.view.Counters().isEmpty());

    // Hidden: the Counters, Phases and Memory blocks; a zoom asks none of their verbs
    for (const TimelineView::Block block : {TimelineView::Block::Counters, TimelineView::Block::Phases,
                                            TimelineView::Block::Memory})
        w.view.SetBlockShown(block, false);
    QTest::qWait(Activity::kSettleMs + 100);
    const int hidden = static_cast<int>(w.connection.calls.size());
    w.view.ZoomBy(4.0);
    w.view.ZoomBy(0.5);
    QTest::qWait(Activity::kSettleMs + MemoryMap::kSettleMs + 300);
    EXPECT_EQ(w.connection.Count(QStringLiteral("ttd/timeline"), hidden), 0) << "hidden counters and phases";
    EXPECT_EQ(w.connection.Count(QStringLiteral("ttd/activity"), hidden), 0) << "a hidden memory block";
}

// R7a: a full repaint of the expanded timeline at 2560 px over the branched session (lanes, filmstrip, blocks with
// their answers). Measured, not asserted (a test checks behavior, not speed): the run prints the numbers
TEST(TtdStudioLiveSession, R7aRepaintAt2560Px)
{
    if (live::Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    Window w;
    for (const TimelineView::Block block : {TimelineView::Block::Input, TimelineView::Block::Phases,
                                            TimelineView::Block::Counters, TimelineView::Block::Memory})
    {
        w.view.SetBlockShown(block, true);
        w.view.SetBlockFolded(block, false);
    }
    w.view.SetExpanded(true);
    w.view.resize(2560, 900);
    w.view.show();
    ASSERT_TRUE(w.Ready());
    ASSERT_TRUE(w.BranchesRead(4));
    // In the history (the blocks and the filmstrip ask nothing while the recording is at its live end)
    ASSERT_TRUE(w.SeekTo(w.session.GetPosition().end - 100)) << w.Where();
    w.view.FitAll();
    // The answers in: the counters, the phases, the memory grid, the filmstrip's pictures
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return !w.activity.BucketAnswer().buckets.isEmpty() && w.memory.Grid().Valid() && !w.activity.Busy() &&
                   !w.memory.Busy() && w.thumbnails.Requests() >= 20;
        },
        kWaitMs))
        << "buckets " << w.activity.BucketAnswer().buckets.size() << ", activity busy " << w.activity.Busy()
        << ", grid " << w.memory.Grid().Valid() << ", memory busy " << w.memory.Busy() << " (" << w.memory.Waiting().toStdString()
        << "), thumbnails asked " << w.thumbnails.Requests() << ", " << w.Where() << ", calls "
        << w.connection.calls.join(QStringLiteral("; ")).right(1500).toStdString();
    QTest::qWait(2000);
    for (const qreal dpr : {1.0, 2.0})
    {
        QImage image(QSize(w.view.width(), w.view.height()) * dpr, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        std::vector<double> ms;
        for (int i = 0; i < 60; ++i)
        {
            QElapsedTimer t;
            t.start();
            w.view.render(&image);
            ms.push_back(t.nsecsElapsed() / 1e6);
        }
        std::sort(ms.begin(), ms.end());
        std::printf("R7a repaint %dx%d @%.0fx: median %.2f ms, p90 %.2f ms, max %.2f ms (60 renders)\n", w.view.width(),
                    w.view.height(), dpr, ms[ms.size() / 2], ms[ms.size() * 9 / 10], ms.back());
        RecordProperty(dpr > 1.5 ? "repaint_ms_median_2x" : "repaint_ms_median_1x",
                       QString::number(ms[ms.size() / 2], 'f', 2).toStdString());
    }
}

// A3: playing backward at 1x, 4x and 16x over the 50k-frame trunk goes on without the UI thread waiting on a call:
// the playhead moves back at each speed; the event loop's longest stall is printed (every call is asynchronous)
TEST(TtdStudioLiveSession, A3PlaysBackwardWithoutBlockingTheUiThread)
{
    if (live::Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    Window w;
    w.view.SetExpanded(true);
    w.view.resize(1600, 600);
    w.view.show();
    ASSERT_TRUE(w.Ready());
    ASSERT_TRUE(w.BranchesRead(4));
    ASSERT_GE(w.session.GetPosition().end - w.session.GetPosition().first, 49000) << "a 50k-frame lineage";
    ASSERT_TRUE(w.SeekTo(w.session.GetPosition().end - 1)) << w.Where();
    w.view.FitAll();
    QTest::qWait(500);
    StallMeter meter;
    for (const int speed : {1, 4, 16})
    {
        const qint64 from = w.session.GetPosition().frame;
        meter.Start();
        w.session.SetSpeed(-speed);
        QTest::qWait(3000);
        const double stall = meter.WorstMs();
        w.session.SetSpeed(0);
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.session.TargetFrame() == w.session.GetPosition().frame; }, kWaitMs));
        const qint64 moved = from - w.session.GetPosition().frame;
        std::printf("A3 -%dx: %lld frames back in 3 s (%.0f frames/s), the UI thread's longest stall %.1f ms\n", speed,
                    static_cast<long long>(moved), moved / 3.0, stall);
        EXPECT_GT(moved, 0) << "-" << speed << "x moves the playhead back";
        EXPECT_TRUE(w.session.Attached());
        QTest::qWait(300);
    }
}

// A2: while the machine records, skimming the filmstrip (zooms, pans, the pointer over it) asks no screen-at and the
// recording stays unpaused; the machine's frame rate before and during the skim is printed
TEST(TtdStudioLiveSession, A2SkimmingWhileRecordingAsksNoPicturesAndKeepsRecording)
{
    if (live::Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    Window w;
    w.view.SetExpanded(false);
    w.view.resize(1600, 360);
    w.view.show();
    ASSERT_TRUE(w.Ready());
    ASSERT_TRUE(w.BranchesRead(4));
    // The machine on at the trunk's live end: the recording goes on (another client starts it)
    const QJsonObject start = VerbPosition(w);
    ASSERT_TRUE(w.SeekTo(w.session.GetPosition().end)) << w.Where();
    // The studio idle first (the picture of that seek answered): the machine starts after it, as another client would
    ASSERT_TRUE(QTest::qWaitFor([&] { return w.connection.pending == 0; }, kWaitMs)) << w.connection.pending;
    QTest::qWait(300);
    ASSERT_EQ(w.connection.pending, 0);
    const int resumed = static_cast<int>(w.connection.calls.size());
    const auto since = [&] { return w.connection.calls.mid(resumed).join(QStringLiteral("; ")).toStdString(); };
    int status = 0;
    if (w.session.GetPosition().state == QLatin1String("detached"))
        w.Call(QStringLiteral("POST"), QStringLiteral("ttd/resume"), QJsonObject{}, &status);
    w.Call(QStringLiteral("POST"), QStringLiteral("resume"), QJsonObject{}, &status);
    ASSERT_EQ(status, 200);
    ASSERT_TRUE(QTest::qWaitFor([&] { return w.session.Recording() && w.session.MachineRunning(); }, kWaitMs))
        << w.Where() << " / " << QJsonDocument(start).toJson().toStdString();

    const auto frameNow = [&] { return VerbPosition(w).value("current").toObject().value("frame").toInteger(); };
    QElapsedTimer clock;
    qint64 f0 = frameNow();
    clock.start();
    QTest::qWait(2000);
    const double fpsBefore = (frameNow() - f0) * 1000.0 / clock.elapsed();

    const int calls = static_cast<int>(w.connection.calls.size());
    f0 = frameNow();
    clock.restart();
    for (int i = 0; i < 30; ++i)
    {
        w.view.ZoomBy(i % 2 == 0 ? 3.0 : 1.0 / 3.0);
        QTest::mouseMove(&w.view, QPoint(100 + i * 45, 40));
        QTest::qWait(60);
    }
    w.view.FitAll();
    QTest::qWait(500);
    const double fpsDuring = (frameNow() - f0) * 1000.0 / clock.elapsed();
    const QJsonObject ttdStatus = w.Call(QStringLiteral("GET"), QStringLiteral("ttd/status")).toObject();
    std::printf("A2 recording: %.1f fps before, %.1f fps while skimming; recording_paused %s\n", fpsBefore, fpsDuring,
                ttdStatus.value("recording_paused").toBool() ? "true" : "false");
    EXPECT_GT(fpsBefore, 0.0) << "the recording went on before the skim; the studio's calls since the resume: " << since();
    EXPECT_EQ(w.connection.Count(QStringLiteral("ttd/screen-at"), calls), 0) << "no picture asked while recording";
    ASSERT_TRUE(ttdStatus.contains("recording_paused")) << QJsonDocument(ttdStatus).toJson().toStdString();
    EXPECT_FALSE(ttdStatus.value("recording_paused").toBool());
    EXPECT_TRUE(w.session.Recording());
    EXPECT_GT(fpsDuring, 0.0) << "the machine went on";

    w.Call(QStringLiteral("POST"), QStringLiteral("pause"), QJsonObject{}, &status);
}

}  // namespace studio
