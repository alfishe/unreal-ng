// S3: the barriers track (GET /ttd/markers on the ruler: read with the lineage, a click seeks to one, [ / ] walk them)
// and the branch verbs the UI reaches (a new branch at the playhead, switch back, prune with a dry run first, save the
// lineage or every branch).
#include "fakeconnection.h"
#include "model/barriers.h"
#include "model/session.h"
#include "widgets/prunedialog.h"
#include "widgets/timelineview.h"

#include <QComboBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTest>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionAt(qint64 frame, int branch = 0, bool history = true)
{
    return QJsonObject{{"frame", frame},       {"tinframe", 120},   {"first", 0},       {"end", 1000},
                       {"state", "detached"},  {"history", history}, {"paused", true},  {"fps", 50.0},
                       {"branch", QJsonObject{{"id", branch}}}};
}

QJsonObject Marker(qint64 frame, qint64 t, const QString& kind, const QString& reason)
{
    return QJsonObject{{"frame", frame}, {"tinframe", t}, {"kind", kind}, {"reason", reason}};
}

QJsonObject Markers(const QJsonArray& list)
{
    return QJsonObject{{"count", list.size()}, {"markers", list}};
}

QJsonObject BranchRow(int id, int parent, const QString& name, qint64 fork, qint64 end, bool active, bool pinned = false,
                      const QString& by = QStringLiteral("mcp"), const QStringList& tags = {})
{
    return QJsonObject{{"id", id},
                       {"parent", parent < 0 ? QJsonValue() : QJsonValue(parent)},
                       {"name", name},
                       {"fork", fork < 0 ? QJsonValue() : QJsonValue(QJsonObject{{"frame", fork}})},
                       {"end", QJsonObject{{"frame", end}}},
                       {"length", end - std::max<qint64>(0, fork)},
                       {"active", active},
                       {"pinned", pinned},
                       {"created_by", by},
                       {"tags", QJsonArray::fromStringList(tags)}};
}

/// A session attached to kId at frame 400 (T 120) of a history 0..1000, its start-up calls answered except the markers
struct Attached
{
    test::FakeConnection connection;
    Session session{connection};

    Attached()
    {
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        QSignalSpy changed(&session, &Session::changed);
        connection.Push("ttd.position", kId, PositionAt(400));
        changed.wait(200);
    }

    void Settle()
    {
        QSignalSpy changed(&session, &Session::changed);
        changed.wait(60);
    }

    QJsonObject LastBody(const QString& path) const
    {
        for (qsizetype i = connection.calls.size() - 1; i >= 0; --i)
            if (connection.calls[i].path.contains(path))
                return connection.calls[i].body.toObject();
        return {};
    }
};
}  // namespace

TEST(TtdStudioBarriers, MarkersParseTimeSortedAndWalkBothWays)
{
    const QVector<Barrier> list = ParseBarriers(Markers({Marker(700, 10, "disk_write", "write track 12"),
                                                         Marker(200, 5, "tape_control", "tape play"),
                                                         Marker(200, 1, "hardware_reset", "reset"),
                                                         QJsonObject{{"kind", "other"}}}));  // no moment: dropped
    ASSERT_EQ(list.size(), 3);
    EXPECT_EQ(list[0].tinframe, 1);
    EXPECT_EQ(list[1].kind, QStringLiteral("tape_control"));
    EXPECT_EQ(list[2].reason, QStringLiteral("write track 12"));
    EXPECT_EQ(BarrierKindName("disk_write"), QStringLiteral("Disk write"));
    EXPECT_EQ(BarrierKindName("future_kind"), QStringLiteral("future_kind"));

    EXPECT_EQ(NextBarrier(list, 200, 1, true), 1);    // strictly after the moment
    EXPECT_EQ(NextBarrier(list, 200, 5, false), 0);
    EXPECT_EQ(NextBarrier(list, 700, 10, true), -1);
    EXPECT_EQ(NextBarrier(list, 100, 0, false), -1);
    EXPECT_EQ(NextBarrier(list, 400, 0, true), 2);
}

TEST(TtdStudioBarriers, TheSessionReadsTheLineagesMarkersAndAgainOnAnotherBranch)
{
    Attached a;
    ASSERT_TRUE(a.connection.Answer("ttd/markers", 200,
                                    Markers({Marker(300, 7, "tape_control", "tape play"),
                                             Marker(600, 0, "debugger_edit", "poke #5C00")})));
    a.Settle();
    ASSERT_EQ(a.session.Barriers().size(), 2);
    EXPECT_EQ(a.session.Barriers()[1].kind, QStringLiteral("debugger_edit"));

    // Another branch: another lineage, its own barriers
    QSignalSpy changed(&a.session, &Session::changed);
    a.connection.Push("ttd.position", kId, PositionAt(400, 3));
    changed.wait(200);
    ASSERT_TRUE(a.connection.Answer("ttd/markers", 200, Markers({})));
    a.Settle();
    EXPECT_TRUE(a.session.Barriers().isEmpty());

    // No history any more: nothing asked, nothing kept
    const int asked = a.connection.Count("ttd/markers");
    a.connection.Push("ttd.position", kId, PositionAt(400, 3, false));
    a.Settle();
    EXPECT_EQ(a.connection.Count("ttd/markers"), asked);
}

TEST(TtdStudioBarriers, AClickOnADiamondAndTheBracketsSeekToTheBarrier)
{
    Attached a;
    ASSERT_TRUE(a.connection.Answer("ttd/markers", 200,
                                    Markers({Marker(300, 7, "tape_control", "tape play"),
                                             Marker(600, 33, "disk_write", "write")})));
    a.Settle();
    TimelineView view(a.session);
    view.resize(1000, 300);
    view.FitAll();
    QApplication::processEvents();

    // The ruler at barrier 600: a diamond there, its hover names it; nothing a little below the ruler
    double x = -1;
    for (int px = 0; px < view.width() && x < 0; ++px)
        if (view.BarrierHit(QPointF(px, TimelineView::kRuler - 6)) == 1)
            x = px;
    ASSERT_GE(x, 0);
    EXPECT_TRUE(view.BarrierText(1).contains(QStringLiteral("Disk write")));
    EXPECT_EQ(view.BarrierHit(QPointF(x, TimelineView::kRuler + 4)), -1);

    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(static_cast<int>(x), TimelineView::kRuler - 6));
    ASSERT_FALSE(a.connection.Pending("ttd/seek").isEmpty());
    QJsonObject seek = a.LastBody("ttd/seek");
    EXPECT_EQ(seek.value("frame").toInteger(), 600);
    EXPECT_EQ(seek.value("tinframe").toInteger(), 33);
    a.connection.Answer("ttd/seek", 200, QJsonObject{});
    a.Settle();

    // [ from 400: back to the tape barrier, at its T-state
    EXPECT_TRUE(view.GoToBarrier(false));
    a.Settle();
    seek = a.LastBody("ttd/seek");
    EXPECT_EQ(seek.value("frame").toInteger(), 300);
    EXPECT_EQ(seek.value("tinframe").toInteger(), 7);
}

TEST(TtdStudioBarriers, ANewBranchGoesAtThePlayheadAndSwitchBackAsksForThePreviousOne)
{
    Attached a;
    a.session.CreateBranchHere(QStringLiteral(" try jump "));
    a.Settle();
    ASSERT_FALSE(a.connection.Pending("ttd/branches").isEmpty());
    const QJsonObject create = a.LastBody("ttd/branches");
    EXPECT_EQ(create.value("frame").toInteger(), 400);
    EXPECT_EQ(create.value("tinframe").toInteger(), 120);
    EXPECT_EQ(create.value("name").toString(), QStringLiteral("try jump"));
    EXPECT_EQ(create.value("created_by").toString(), QStringLiteral("ttd-studio"));

    // An empty name: the emulator picks one
    a.session.CreateBranchHere(QString());
    a.Settle();
    EXPECT_FALSE(a.LastBody("ttd/branches").contains("name"));

    a.session.SwitchBack();
    a.Settle();
    ASSERT_FALSE(a.connection.Pending("ttd/branches/switch").isEmpty());
    EXPECT_EQ(a.LastBody("ttd/branches/switch").value("to").toString(), QStringLiteral("previous"));
}

TEST(TtdStudioBarriers, PruneRunsDryFirstAndOnlyTheConfirmedCallDeletes)
{
    Attached a;
    bool dryOk = false;
    QJsonObject dryAnswer;
    a.session.PruneBranches(QJsonObject{{"pinned", false}, {"created_by", "mcp"}}, true,
                            [&](bool ok, const QJsonObject& answer) {
                                dryOk = ok;
                                dryAnswer = answer;
                            });
    QJsonObject body = a.LastBody("ttd/branches/prune");
    EXPECT_TRUE(body.value("dry_run").toBool());
    EXPECT_EQ(body.value("created_by").toString(), QStringLiteral("mcp"));
    const int listReads = a.connection.Count("ttd/branches?");
    ASSERT_TRUE(a.connection.Answer(
        "ttd/branches/prune", 200,
        QJsonObject{{"dry_run", true},
                    {"would_delete", QJsonArray{QJsonObject{{"id", 4}, {"name", "probe-1"}},
                                                QJsonObject{{"id", 5}, {"name", ""}}}},
                    {"frames", 120}}));
    EXPECT_TRUE(dryOk);
    EXPECT_EQ(PruneNames(dryAnswer, 1), QStringLiteral("probe-1 +1 more"));
    EXPECT_EQ(PruneNames(dryAnswer, 5), QStringLiteral("probe-1, #5"));
    EXPECT_EQ(a.connection.Count("ttd/branches?"), listReads);  // a dry run changes nothing

    a.session.PruneBranches(QJsonObject{{"pinned", false}}, false, {});
    EXPECT_FALSE(a.LastBody("ttd/branches/prune").value("dry_run").toBool(true));
    ASSERT_TRUE(a.connection.Answer("ttd/branches/prune", 200, QJsonObject{{"deleted", QJsonArray{}}}));
    EXPECT_GT(a.connection.Count("ttd/branches?"), listReads);  // the tree read again
}

TEST(TtdStudioBarriers, ThePruneFormBuildsTheFilterAndCountsWhatTheEmulatorWouldPick)
{
    Attached a;
    const QVector<Branch> rows = ParseBranches(QJsonObject{
        {"branches", QJsonArray{BranchRow(0, -1, "trunk", -1, 1000, true, false, "user"),
                                BranchRow(1, 0, "probe-a", 100, 130, false, false, "mcp", {"probe"}),
                                BranchRow(2, 0, "probe-b", 200, 900, false, false, "mcp"),
                                BranchRow(3, 0, "keep", 300, 310, false, true, "mcp", {"probe"}),
                                BranchRow(4, 0, "mine", 400, 420, false, false, "ttd-studio")}}});
    ASSERT_EQ(rows.size(), 5);
    PruneDialog form(rows);
    EXPECT_EQ(form.Filter(), (QJsonObject{{"pinned", false}}));
    EXPECT_EQ(form.Matching(), 3);  // the trunk and the pinned one stay
    EXPECT_EQ(form.createdBy->count(), 3);  // anyone, mcp, ttd-studio

    form.createdBy->setCurrentText(QStringLiteral("mcp"));
    form.shorterThan->setValue(50);
    EXPECT_EQ(form.Matching(), 1);  // probe-a (30 frames); probe-b is long, keep is pinned
    const QJsonObject filter = form.Filter();
    EXPECT_EQ(filter.value("created_by").toString(), QStringLiteral("mcp"));
    EXPECT_EQ(filter.value("max_length").toInt(), 49);  // inclusive bound
    form.namePrefix->setText(QStringLiteral("zzz"));
    EXPECT_EQ(form.Matching(), 0);
    EXPECT_EQ(form.Filter().value("name_prefix").toString(), QStringLiteral("zzz"));
}

TEST(TtdStudioBarriers, SavingWritesTheLineageOrEveryBranch)
{
    Attached a;
    bool ok = false;
    QString text;
    a.session.SaveHistory(QStringLiteral("/tmp/x/lineage.ttd"), true, [&](bool good, const QString& t) {
        ok = good;
        text = t;
    });
    QJsonObject body = a.LastBody("ttd/dump");
    EXPECT_EQ(body.value("path").toString(), QStringLiteral("/tmp/x/lineage.ttd"));
    EXPECT_TRUE(body.value("lineage").toBool());
    ASSERT_TRUE(a.connection.Answer("ttd/dump", 200, QJsonObject{{"ok", true}, {"bytes", 4096}}));
    EXPECT_TRUE(ok);
    EXPECT_EQ(text, QStringLiteral("4096"));

    a.session.SaveHistory(QStringLiteral("/tmp/x/all.ttd"), false, [&](bool good, const QString& t) {
        ok = good;
        text = t;
    });
    EXPECT_FALSE(a.LastBody("ttd/dump").value("lineage").toBool(true));
    ASSERT_TRUE(a.connection.Answer("ttd/dump", 409, QJsonObject{{"error", "disk refused"}}));
    EXPECT_FALSE(ok);
    EXPECT_FALSE(text.isEmpty());
}

}  // namespace studio
