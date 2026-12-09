// The phases and counters of the timeline's blocks (README §7.0, 7.5): the timeline verb's answer parsed, the calls
// Activity makes (only for what is shown, never while recording, one in flight), the collapsed / expanded view.
#include "fakeconnection.h"
#include "model/activity.h"
#include "model/session.h"
#include "widgets/timelineview.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionAt(int branch, const QString& state = QStringLiteral("detached"), qint64 end = 1000)
{
    return QJsonObject{{"frame", 500}, {"tinframe", 0}, {"first", 0}, {"end", end}, {"state", state},
                       {"history", true}, {"paused", true}, {"fps", 50.0}, {"branch", QJsonObject{{"id", branch}}}};
}

QJsonObject FactsAt(qint64 from, qint64 to, int out, int ayOut, int ram, const QJsonArray& tags = {})
{
    QJsonArray devices;
    if (ayOut > 0)
        devices.append(QJsonObject{{"device", 1}, {"in", 0}, {"out", ayOut}});
    devices.append(QJsonObject{{"slot", "hdd0"}, {"sectors", 3}});  // a media slot: not a port device
    return QJsonObject{{"frame_start", from}, {"frame_end", to}, {"tags", tags},      {"out", out},
                       {"in", 2},             {"ram_pieces", ram}, {"screen_frames", 1}, {"devices", devices}};
}

QJsonObject TimelineBody(const QJsonArray& phases, const QJsonArray& buckets, const QJsonArray& missing = {})
{
    return QJsonObject{{"from_frame", 0},
                       {"to_frame", 999},
                       {"devices", QJsonArray{QJsonObject{{"name", "ULA"}}, QJsonObject{{"name", "AY"}}}},
                       {"phases", phases},
                       {"buckets", buckets},
                       {"missing", missing}};
}

/// A session attached to kId on branch 0 with a history 0..1000
struct Attached
{
    test::FakeConnection connection;
    Session session{connection};
    Activity activity{session, connection};

    Attached()
    {
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        connection.Push("ttd.position", kId, PositionAt(0));
        QSignalSpy changed(&session, &Session::changed);
        changed.wait(200);  // the position reaches Activity on the UI tick
    }

    int TimelineCalls() const
    {
        return connection.Count("ttd/timeline");
    }
};
}  // namespace

TEST(TtdStudioActivity, TheAnswerParsesPhasesBucketsAndPerDeviceCounters)
{
    const TimelineAnswer a = ParseTimeline(
        TimelineBody(QJsonArray{FactsAt(0, 99, 5, 0, 7, QJsonArray{"tape", "input"})},
                     QJsonArray{FactsAt(0, 49, 10, 4, 1), FactsAt(50, 99, 0, 0, 0)}, QJsonArray{QJsonObject{{"fact", "halt"}}}));
    EXPECT_EQ(a.devices, (QStringList{"ULA", "AY"}));
    EXPECT_EQ(a.missing, QStringList{"halt"});
    ASSERT_EQ(a.phases.size(), 1);
    EXPECT_EQ(a.phases[0].from, 0);
    EXPECT_EQ(a.phases[0].to, 99);
    EXPECT_EQ(a.phases[0].tags, (QStringList{"tape", "input"}));
    ASSERT_EQ(a.buckets.size(), 2);
    EXPECT_EQ(a.buckets[0].values.value("out"), 10);
    EXPECT_EQ(a.buckets[0].values.value("out:AY"), 4) << "devices[] by index into the answer's device names";
    EXPECT_EQ(a.buckets[0].values.value("ram_pieces"), 1);
    EXPECT_FALSE(a.buckets[0].values.contains("out:hdd0")) << "a media slot is no port device";

    EXPECT_EQ(DefaultCounters(a), (QStringList{"out:AY", "ram_pieces", "screen_frames"}))
        << "OUT of the devices used, RAM changed, screen frames";
    EXPECT_EQ(CounterLabel("out:AY", a.devices), "OUT AY");
    EXPECT_EQ(CounterMissing("halted_frames", a), "not recorded (halt)");
    EXPECT_EQ(CounterMissing("out", a), "");
    const TimelineAnswer noPorts = ParseTimeline(TimelineBody({}, {}, QJsonArray{QJsonObject{{"fact", "ports"}}}));
    EXPECT_EQ(CounterMissing("out:AY", noPorts), "no port journal");
}

TEST(TtdStudioActivity, DeviceRowsGetShortLabelsAndKeepTheFullNameForMenus)
{
    const QStringList devices{"Keyboard / Beeper / Border / MIC+EAR", "AY / TurboSound register select (chip select)",
                              "AY / TurboSound data", "Memory paging (RAM bank, shadow screen, ROM)",
                              "Beta128 FDC track", "Mouse / X", "Mouse / Y X"};
    EXPECT_EQ(ShortDeviceNames(devices), (QStringList{"Keyboard MIC+EAR", "AY select", "AY data", "Memory paging",
                                                      "Beta128 FDC track", "Mouse / X", "Mouse / Y X"}))
        << "a label two devices would share (\"Mouse X\") stays the full name";
    EXPECT_EQ(CounterLabel("out:AY / TurboSound data", devices), "OUT AY data");
    EXPECT_EQ(CounterLabel("out:AY / TurboSound data", devices, true), "OUT AY / TurboSound data");
}

TEST(TtdStudioActivity, OnlyWhatIsShownIsAskedOncePerLineageAndNeverWhileRecording)
{
    Attached a;
    EXPECT_EQ(a.TimelineCalls(), 0) << "nothing shown, nothing asked";

    a.activity.WantPhases(true);
    ASSERT_EQ(a.connection.Pending("ttd/timeline").size(), 1);
    const QString path = a.connection.calls[a.connection.Pending("ttd/timeline").first()].path;
    EXPECT_FALSE(path.contains("from_frame")) << "the phases of the whole lineage: " << path.toStdString();
    EXPECT_FALSE(path.contains("buckets=true"));
    // The counters' window waits for the phases' answer: one call in flight
    a.activity.WantBuckets(100, 400, 200);
    QTest::qWait(Activity::kSettleMs + 50);
    EXPECT_EQ(a.connection.Pending("ttd/timeline").size(), 1);
    ASSERT_TRUE(a.connection.Answer("ttd/timeline", 200, TimelineBody(QJsonArray{FactsAt(0, 999, 1, 0, 1)}, {})));
    EXPECT_EQ(a.activity.PhaseAnswer().phases.size(), 1);
    ASSERT_EQ(a.connection.Pending("ttd/timeline?").size(), 1) << "then the buckets";
    const QString buckets = a.connection.calls[a.connection.Pending("ttd/timeline?").first()].path;
    // The view and the next page (a play's page turn), at the view's resolution
    EXPECT_TRUE(buckets.contains("from_frame=100&to_frame=701&buckets=true&limit=400")) << buckets.toStdString();
    ASSERT_TRUE(a.connection.Answer("ttd/timeline?", 200, TimelineBody({}, QJsonArray{FactsAt(100, 400, 3, 2, 1)})));
    EXPECT_EQ(a.activity.BucketAnswer().buckets.size(), 1);

    // The same lineage and window: not asked again
    const int calls = a.TimelineCalls();
    a.activity.WantPhases(false);
    a.activity.WantPhases(true);
    a.connection.Push("ttd.position", kId, PositionAt(0));
    QSignalSpy changed(&a.session, &Session::changed);
    changed.wait(100);
    EXPECT_EQ(a.TimelineCalls(), calls);

    // Recording: nothing asked while it grows; once it stops, the new lineage is read
    a.connection.Push("ttd.position", kId, PositionAt(0, "recording", 1200));
    changed.wait(100);
    EXPECT_EQ(a.TimelineCalls(), calls) << "the verb parks a live recording";
    EXPECT_FALSE(a.activity.Waiting().isEmpty());
    a.connection.Push("ttd.position", kId, PositionAt(0, "detached", 1300));
    ASSERT_TRUE(QTest::qWaitFor([&] { return a.TimelineCalls() > calls; }, 1000));
    EXPECT_TRUE(a.activity.PhaseAnswer().phases.isEmpty()) << "the old lineage's phases are dropped";

    // The machine plays: the verb would hold it for the whole call (owner: emulation comes first); read on its pause
    while (!a.connection.Pending("ttd/timeline").isEmpty())
        ASSERT_TRUE(a.connection.Answer("ttd/timeline", 200, TimelineBody(QJsonArray{FactsAt(0, 1299, 1, 0, 1)}, {})));
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    changed.wait(100);
    const int played = a.TimelineCalls();
    a.connection.Push("ttd.position", kId, PositionAt(0, "detached", 1400));
    changed.wait(100);
    EXPECT_EQ(a.TimelineCalls(), played) << "nothing asked while the machine runs";
    EXPECT_TRUE(a.activity.Waiting().startsWith("playing")) << a.activity.Waiting().toStdString();
    a.connection.Push("run.state", kId, QJsonObject{{"state", "paused"}});
    ASSERT_TRUE(QTest::qWaitFor([&] { return a.TimelineCalls() > played; }, 1000));
}

TEST(TtdStudioActivity, AViewWiderThanTheVerbsLimitAsksItsWindowOnce)
{
    // 2560 px: about 800 columns wanted, the verb gives at most kMaxBuckets; the answer is the best there is
    Attached a;
    a.activity.WantBuckets(0, 999, 800);
    ASSERT_TRUE(QTest::qWaitFor([&] { return a.connection.Pending("ttd/timeline?").size() == 1; }, 1000));
    const QString path = a.connection.calls[a.connection.Pending("ttd/timeline?").first()].path;
    EXPECT_TRUE(path.contains(QStringLiteral("limit=%1").arg(Activity::kMaxBuckets))) << path.toStdString();
    ASSERT_TRUE(a.connection.Answer("ttd/timeline?", 200, TimelineBody({}, QJsonArray{FactsAt(0, 999, 3, 2, 1)})));
    QTest::qWait(Activity::kSettleMs + 50);
    EXPECT_EQ(a.TimelineCalls(), 1) << "asked again after its answer";
    EXPECT_FALSE(a.activity.Busy());
    // The default rows worked out with the answer (not on every paint)
    EXPECT_EQ(a.activity.DefaultCounterIds(), DefaultCounters(a.activity.BucketAnswer()));
    EXPECT_TRUE(a.activity.DefaultCounterIds().contains("out:AY"));
}

TEST(TtdStudioActivity, ACallOfTheOldAttachDoesNotHoldTheNewOneBack)
{
    Attached a;
    a.activity.WantPhases(true);
    ASSERT_EQ(a.connection.Pending("ttd/timeline").size(), 1);
    // The emulator restarts with the call out: its answer never comes back to this attach
    a.connection.SetOpen(false);
    a.connection.SetOpen(true);
    a.connection.Answer("/api/v1/emulator$", 200,
                        QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
    a.connection.Answer("ttd/position", 404, QJsonObject{});
    a.connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
    a.connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
    const int before = a.TimelineCalls();
    a.connection.Push("ttd.position", kId, PositionAt(0));
    ASSERT_TRUE(QTest::qWaitFor([&] { return a.TimelineCalls() > before; }, 1000))
        << "the new attach's history is read (it hung on \"reading\" after an emulator restart)";
}

TEST(TtdStudioActivity, CollapsedShowsNoBlocksExpandedAsksForTheVisibleWindow)
{
    Attached a;
    TimelineView view(a.session, nullptr, &a.activity);
    view.SetExpanded(false);
    view.SetBlockShown(TimelineView::Block::Phases, true);
    view.SetBlockShown(TimelineView::Block::Counters, true);
    view.SetBlockFolded(TimelineView::Block::Phases, false);
    view.SetBlockFolded(TimelineView::Block::Counters, false);
    view.resize(1200, 600);
    view.FitAll();
    QTest::qWait(Activity::kSettleMs + 50);
    EXPECT_EQ(a.TimelineCalls(), 0) << "collapsed: no block, no call";
    EXPECT_TRUE(view.BlockRect(TimelineView::Block::Phases).isEmpty());

    view.SetExpanded(true);
    ASSERT_EQ(a.connection.Pending("ttd/timeline").size(), 1) << "the phases at once";
    ASSERT_TRUE(a.connection.Answer("ttd/timeline", 200,
                                    TimelineBody(QJsonArray{FactsAt(0, 299, 1, 0, 1, QJsonArray{"tape"}),
                                                            FactsAt(300, 999, 1, 0, 1, QJsonArray{"sound"})},
                                                 {})));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.connection.Pending("ttd/timeline?").isEmpty(); }, 1000))
        << "the counters' window once the view settles";
    const QString path = a.connection.calls[a.connection.Pending("ttd/timeline?").first()].path;
    EXPECT_TRUE(path.contains("from_frame=0&to_frame=999&buckets=true")) << "the history in view: " << path.toStdString();
    ASSERT_TRUE(a.connection.Answer("ttd/timeline?", 200,
                                    TimelineBody({}, QJsonArray{FactsAt(0, 499, 100, 50, 10), FactsAt(500, 999, 0, 0, 0)})));

    // The blocks stack under the (absent) filmstrip in their order: input, phases, counters
    const QRectF input = view.BlockRect(TimelineView::Block::Input);
    const QRectF phases = view.BlockRect(TimelineView::Block::Phases);
    const QRectF counters = view.BlockRect(TimelineView::Block::Counters);
    ASSERT_FALSE(phases.isEmpty());
    ASSERT_FALSE(counters.isEmpty());
    EXPECT_LE(input.bottom(), phases.top());
    EXPECT_LE(phases.bottom(), counters.top());
    EXPECT_EQ(view.Counters(), (QStringList{"out:AY", "ram_pieces", "screen_frames"}));
    EXPECT_EQ(counters.height(), TimelineView::kBlockTitle + 3 * TimelineView::kCounterRow + 4);

    // Pointing: a phase, a counter's bucket
    const double phaseY = phases.top() + TimelineView::kPhaseRow / 2.0;  // the bar shares the title's row
    const double counterY = counters.top() + TimelineView::kBlockTitle + TimelineView::kCounterRow / 2.0;
    const double xLeft = view.width() * 0.3;  // frames about 200..300 of the fitted history
    const double xRight = view.width() * 0.9;
    EXPECT_EQ(view.PhaseHit(QPointF(xLeft, phaseY)), 0);
    EXPECT_EQ(view.PhaseHit(QPointF(xRight, phaseY)), 1);
    EXPECT_EQ(view.CounterHit(QPointF(xLeft, counterY)), (QPair<int, int>{0, 0}));
    EXPECT_EQ(view.CounterHit(QPointF(xRight, counterY)), (QPair<int, int>{0, 1}));

    // Folded: the title row only; a folded or hidden block asks nothing
    view.SetBlockFolded(TimelineView::Block::Counters, true);
    EXPECT_EQ(view.BlockRect(TimelineView::Block::Counters).height(), TimelineView::kBlockTitle);
    EXPECT_EQ(view.CounterHit(QPointF(xLeft, counterY)), (QPair<int, int>{-1, -1}));
    view.SetBlockShown(TimelineView::Block::Phases, false);
    EXPECT_TRUE(view.BlockRect(TimelineView::Block::Phases).isEmpty());
    const int calls = a.TimelineCalls();
    view.ZoomBy(2);
    QTest::qWait(Activity::kSettleMs + 50);
    EXPECT_EQ(a.TimelineCalls(), calls) << "a zoom with the counters folded asks nothing";
    view.SetBlockFolded(TimelineView::Block::Counters, false);
    ASSERT_TRUE(QTest::qWaitFor([&] { return a.TimelineCalls() > calls; }, 1000)) << "unfolded: the zoomed window";
    view.SetExpanded(false);
}

}  // namespace studio
