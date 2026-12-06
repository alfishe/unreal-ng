// Find and Why (README §7.2, 7.3): the queries find-event is asked, the walk in windows (the window after the playhead
// first, one call in flight, Stop after the window), the hits and their seek; the cause chain's tree and Follow's
// grafting; nothing asked while a recording runs.
#include "fakeconnection.h"
#include "model/causechain.h"
#include "model/finder.h"
#include "model/session.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QUrlQuery>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionAt(qint64 frame, const QString& state = QStringLiteral("detached"), qint64 end = 10000,
                       int branch = 0)
{
    return QJsonObject{{"frame", frame}, {"tinframe", 0},    {"first", 0},   {"end", end},  {"state", state},
                       {"history", true}, {"paused", true}, {"fps", 50.0}, {"branch", QJsonObject{{"id", branch}}}};
}

QJsonObject Hit(qint64 frame, qint64 tin, int pc = 0x8000)
{
    return QJsonObject{{"frame", frame}, {"tinframe", tin}, {"pc", pc},        {"code_page", 2},
                       {"text", "LD (HL),A"}, {"before", 3},  {"after", 0}, {"why", "becomes 0"}};
}

QJsonObject Hits(const QJsonArray& hits, bool more = false, qint64 next = -1, const char* nextKey = "next_from_frame")
{
    QJsonObject o{{"hits", hits}, {"more", more}, {"barriers", QJsonArray{}}};
    if (more)
        o.insert(QLatin1String(nextKey), next);
    return o;
}

/// The query of the oldest find-event call not answered yet
QUrlQuery PendingQuery(test::FakeConnection& c, const QString& verb = QStringLiteral("ttd/find-event"))
{
    const QVector<int> pending = c.Pending(verb);
    if (pending.isEmpty())
        return {};
    const QString path = c.calls[pending.first()].path;
    return QUrlQuery(path.mid(path.indexOf(QLatin1Char('?')) + 1));
}

struct Attached
{
    test::FakeConnection connection;
    Session session{connection};
    Finder finder{session, connection};
    CauseChain why{session, connection};

    explicit Attached(qint64 frame = 5000, const QString& state = QStringLiteral("detached"))
    {
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        connection.Push("ttd.position", kId, PositionAt(frame, state));
        QSignalSpy changed(&session, &Session::changed);
        changed.wait(200);
    }

    FindQuery Becomes(int value) const
    {
        FindQuery q;
        q.addr = QStringLiteral("#5C78");
        q.cond = QStringLiteral("becomes");
        q.value = QString::number(value);
        return q;
    }
};
}  // namespace

TEST(TtdStudioFind, AQueryGivesTheVerbsParameters)
{
    FindQuery q;
    q.addr = QStringLiteral("#5C78");
    q.cond = QStringLiteral("becomes");
    q.value = QStringLiteral("$10");
    QString error;
    const QUrlQuery p = q.Params(&error);
    EXPECT_TRUE(error.isEmpty());
    EXPECT_EQ(p.queryItemValue("kind"), "mem");
    EXPECT_EQ(p.queryItemValue("addr"), "23672");
    EXPECT_EQ(p.queryItemValue("cond"), "becomes");
    EXPECT_EQ(p.queryItemValue("value"), "16");

    q.value.clear();
    EXPECT_TRUE(q.Params(&error).isEmpty());
    EXPECT_FALSE(error.isEmpty());

    FindQuery port;
    port.kind = QStringLiteral("port");
    port.port = QStringLiteral("0xFE");
    port.portMask = QStringLiteral("#FF");
    error.clear();
    const QUrlQuery pp = port.Params(&error);
    EXPECT_EQ(pp.queryItemValue("dir"), "out");
    EXPECT_EQ(pp.queryItemValue("port"), "254");
    EXPECT_EQ(pp.queryItemValue("port_mask"), "255");
    EXPECT_FALSE(pp.hasQueryItem("value"));
}

TEST(TtdStudioFind, APageSearchesThatPageWhereverItIsMapped)
{
    FindQuery q;
    q.addr = QStringLiteral("#1234");
    q.page = QStringLiteral("5");
    QString error;
    EXPECT_EQ(q.Params(&error).queryItemValue("phys_page"), "5");
    EXPECT_EQ(q.Describe(), "mem #1234 RAM 5 changed");

    FindQuery code;
    code.kind = QStringLiteral("exec");
    code.addr = QStringLiteral("#0000");
    code.addrTo = QStringLiteral("#1FFF");
    code.page = QStringLiteral("ROM");
    EXPECT_EQ(code.Params(&error).queryItemValue("phys_page"), "rom");
    EXPECT_EQ(code.Describe(), "exec #0000..#1FFF ROM");

    code.page.clear();
    EXPECT_FALSE(code.Params(&error).hasQueryItem("phys_page")) << "no page: the one mapped at each moment";
    code.page = QStringLiteral("256");
    error.clear();
    EXPECT_TRUE(code.Params(&error).isEmpty());
    EXPECT_FALSE(error.isEmpty());
}

TEST(TtdStudioFind, NextWalksWindowsFromThePlayheadAndLandsOnTheHit)
{
    Attached a;
    a.finder.Find(a.Becomes(0), Finder::Mode::Next);
    ASSERT_EQ(a.connection.Pending("ttd/find-event").size(), 1);
    QUrlQuery q = PendingQuery(a.connection);
    EXPECT_EQ(q.queryItemValue("order"), "first");
    EXPECT_EQ(q.queryItemValue("from_frame"), "5000");
    EXPECT_EQ(q.queryItemValue("to_frame"), QString::number(5000 + Finder::kWindowFrames - 1));

    // A hit before the playhead's moment in its own frame is not "next"; the first window has nothing after it
    a.connection.Push("ttd.position", kId, PositionAt(5000));
    ASSERT_TRUE(a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{})));
    ASSERT_EQ(a.connection.Pending("ttd/find-event").size(), 1);  // one call in flight: the next window now
    q = PendingQuery(a.connection);
    EXPECT_EQ(q.queryItemValue("from_frame"), QString::number(5000 + Finder::kWindowFrames));
    EXPECT_EQ(q.queryItemValue("to_frame"), "9999");  // the lineage's last frame that ended

    ASSERT_TRUE(a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{Hit(9100, 3000), Hit(9500, 100)})));
    EXPECT_FALSE(a.finder.Busy());
    ASSERT_EQ(a.finder.Hits().size(), 2);
    EXPECT_EQ(a.finder.Selected(), 0);
    // The playhead goes to the hit's frame and T-state
    ASSERT_EQ(a.connection.Pending("ttd/seek").size(), 1);
    const QJsonObject seek = a.connection.calls[a.connection.Pending("ttd/seek").first()].body.toObject();
    EXPECT_EQ(seek.value("frame").toInteger(), 9100);
    EXPECT_EQ(seek.value("tinframe").toInteger(), 3000);
    EXPECT_EQ(a.connection.Count("ttd/find-event"), 2);
}

TEST(TtdStudioFind, PreviousAsksTheLastHitsOfTheWindowBeforeThePlayhead)
{
    Attached a;
    a.finder.Find(a.Becomes(0), Finder::Mode::Previous);
    const QUrlQuery q = PendingQuery(a.connection);
    EXPECT_EQ(q.queryItemValue("order"), "last");
    EXPECT_EQ(q.queryItemValue("to_frame"), "5000");
    EXPECT_EQ(q.queryItemValue("from_frame"), QString::number(5000 - Finder::kWindowFrames + 1));
    ASSERT_TRUE(a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{Hit(2100, 5), Hit(4000, 10)})));
    ASSERT_EQ(a.finder.Selected(), 1);
    EXPECT_EQ(a.finder.Hits()[1].frame, 4000);
}

TEST(TtdStudioFind, AllFollowsPagesWrapsToTheStartAndThenNeedsNoCall)
{
    Attached a(9000);
    a.finder.Find(a.Becomes(0), Finder::Mode::All);
    // From the playhead to the end: the verb's page is full, its next_from_frame goes on
    ASSERT_TRUE(a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{Hit(9001, 0)}, true, 9002)));
    EXPECT_EQ(PendingQuery(a.connection).queryItemValue("from_frame"), "9002");
    ASSERT_TRUE(a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{Hit(9900, 0)})));
    // Then from the first frame to the playhead
    QUrlQuery q = PendingQuery(a.connection);
    EXPECT_EQ(q.queryItemValue("from_frame"), "0");
    EXPECT_EQ(q.queryItemValue("to_frame"), QString::number(Finder::kWindowFrames - 1));
    while (a.connection.Pending("ttd/find-event").size() == 1)
    {
        const qint64 from = PendingQuery(a.connection).queryItemValue("from_frame").toLongLong();
        a.connection.Answer("ttd/find-event", 200, Hits(from == 3000 ? QJsonArray{Hit(3500, 7)} : QJsonArray{}));
    }
    EXPECT_FALSE(a.finder.Busy());
    EXPECT_EQ(a.finder.Hits().size(), 3);
    EXPECT_LE(PendingQuery(a.connection).queryItemValue("to_frame").toLongLong(), 8999);
    const int calls = a.finder.Requests();

    // Every hit known: Previous from the playhead (9000) picks 3500 without a call
    a.finder.Find(a.Becomes(0), Finder::Mode::Previous);
    EXPECT_EQ(a.finder.Requests(), calls);
    ASSERT_GE(a.finder.Selected(), 0);
    EXPECT_EQ(a.finder.Hits()[a.finder.Selected()].frame, 3500);
}

TEST(TtdStudioFind, StopEndsAfterTheWindowInFlightAndANewQueryDropsTheHits)
{
    Attached a(0);
    a.finder.Find(a.Becomes(0), Finder::Mode::All);
    a.finder.Stop();
    EXPECT_TRUE(a.finder.Busy());  // the window in flight still comes back
    ASSERT_TRUE(a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{Hit(10, 1)})));
    EXPECT_FALSE(a.finder.Busy());
    EXPECT_TRUE(a.connection.Pending("ttd/find-event").isEmpty());
    EXPECT_EQ(a.finder.Hits().size(), 1);

    a.finder.Find(a.Becomes(5), Finder::Mode::All);
    EXPECT_TRUE(a.finder.Hits().isEmpty());
    ASSERT_EQ(a.finder.History().size(), 2);
    EXPECT_EQ(a.finder.History().first().value, "5");
}

TEST(TtdStudioFind, ARunningRecordingIsNotAskedUntilItPauses)
{
    Attached a(5000, QStringLiteral("recording"));
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    QSignalSpy changed(&a.session, &Session::changed);
    changed.wait(200);
    ASSERT_TRUE(a.session.MachineRunning());
    a.finder.Find(a.Becomes(0), Finder::Mode::Next);
    EXPECT_TRUE(a.finder.WaitingForPause());
    EXPECT_EQ(a.connection.Count("ttd/find-event"), 0);
    EXPECT_EQ(a.finder.Status(), "pause to search");

    a.connection.Push("run.state", kId, QJsonObject{{"state", "paused"}});
    changed.wait(200);
    EXPECT_EQ(a.connection.Count("ttd/find-event"), 1);
}

TEST(TtdStudioFind, AnotherBranchDropsTheHits)
{
    Attached a(0);
    a.finder.Find(a.Becomes(0), Finder::Mode::All);
    while (a.connection.Pending("ttd/find-event").size() == 1)
        a.connection.Answer("ttd/find-event", 200, Hits(QJsonArray{Hit(20, 1)}));
    ASSERT_EQ(a.finder.Hits().size(), 1);
    a.connection.Push("ttd.position", kId, PositionAt(0, QStringLiteral("detached"), 10000, 3));
    QSignalSpy changed(&a.session, &Session::changed);
    changed.wait(200);
    EXPECT_TRUE(a.finder.Hits().isEmpty());
}

TEST(TtdStudioWhy, AnInputNamesTheTargetOfAFollow)
{
    WhyTarget t;
    ASSERT_TRUE(WhyTarget::FromInput(QStringLiteral("(#C003 RAM 0)=#03"), t));
    EXPECT_TRUE(t.memory);
    EXPECT_EQ(t.addr, 0xC003);
    EXPECT_EQ(t.physPage, 0);
    ASSERT_TRUE(WhyTarget::FromInput(QStringLiteral("(#0038 ROM)=#F3"), t));
    EXPECT_EQ(t.physPage, -1);
    ASSERT_TRUE(WhyTarget::FromInput(QStringLiteral("BC'=#1234"), t));
    EXPECT_FALSE(t.memory);
    EXPECT_EQ(t.reg, "BC'");
    EXPECT_FALSE(WhyTarget::FromInput(QStringLiteral("=#03"), t));
}

TEST(TtdStudioWhy, TheChainIsATreeAndFollowGraftsUnderTheStoppedLink)
{
    Attached a;
    WhyTarget target;
    target.addr = 0x5C78;
    a.why.Ask(target);
    QUrlQuery q = PendingQuery(a.connection, QStringLiteral("ttd/cause-chain"));
    EXPECT_EQ(q.queryItemValue("addr"), "23672");
    EXPECT_EQ(q.queryItemValue("frame"), "5000");

    const QJsonArray links{
        QJsonObject{{"id", 0}, {"parent", -1}, {"depth", 0}, {"kind", "store"}, {"name", "(#5C78 RAM 5)"}, {"value", 3},
                    {"frame", 4990}, {"tinframe", 100}, {"pc", 0x8A14}, {"code_page", 2}, {"text", "LD (HL),A"},
                    {"inputs", QJsonArray{"A=#03"}}},
        QJsonObject{{"id", 1}, {"parent", 0}, {"depth", 1}, {"kind", "load"}, {"name", "A"}, {"value", 3},
                    {"frame", 4990}, {"tinframe", 50}, {"pc", 0x8A0E}, {"code_page", 2}, {"text", "LD A,(IX+3)"},
                    {"inputs", QJsonArray{"(#C003 RAM 0)=#03", "IX=#C000"}}, {"stop", "depth"}},
        QJsonObject{{"id", 2}, {"parent", -1}, {"depth", 0}, {"kind", "initial"}, {"name", "HL"}, {"value", 0}},
    };
    ASSERT_TRUE(a.connection.Answer("ttd/cause-chain", 200,
                                    QJsonObject{{"links", links}, {"frames_traced", 1}, {"stops", 1}}));
    ASSERT_EQ(a.why.Links().size(), 3);
    EXPECT_TRUE(a.why.Links()[1].CanFollow());
    EXPECT_FALSE(a.why.Links()[0].CanFollow());

    // Two inputs: two calls, one at a time, at the stopped link's moment
    a.why.Follow(1);
    EXPECT_FALSE(a.why.Links()[1].CanFollow());
    ASSERT_EQ(a.connection.Pending("ttd/cause-chain").size(), 1);
    q = PendingQuery(a.connection, QStringLiteral("ttd/cause-chain"));
    EXPECT_EQ(q.queryItemValue("addr"), QString::number(0xC003));
    EXPECT_EQ(q.queryItemValue("phys_page"), "0");
    EXPECT_EQ(q.queryItemValue("frame"), "4990");
    EXPECT_EQ(q.queryItemValue("tinframe"), "50");
    const QJsonArray grafted{QJsonObject{{"id", 0}, {"parent", -1}, {"depth", 0}, {"kind", "block"},
                                         {"name", "(#C003 RAM 0)"}, {"value", 3}, {"frame", 4000}, {"tinframe", 20}}};
    ASSERT_TRUE(a.connection.Answer("ttd/cause-chain", 200, QJsonObject{{"links", grafted}}));
    q = PendingQuery(a.connection, QStringLiteral("ttd/cause-chain"));
    EXPECT_EQ(q.queryItemValue("reg"), "IX");
    ASSERT_TRUE(a.connection.Answer("ttd/cause-chain", 200,
                                    QJsonObject{{"links", QJsonArray{QJsonObject{{"parent", -1}, {"kind", "constant"},
                                                                                 {"name", "IX"}, {"value", 0xC000}}}}}));
    EXPECT_FALSE(a.why.Busy());
    ASSERT_EQ(a.why.Links().size(), 5);
    EXPECT_EQ(a.why.Links()[3].parent, 1);
    EXPECT_EQ(a.why.Links()[3].depth, 2);
    // The tree shows the grafted links under their parent, before the second root
    EXPECT_EQ(a.why.TreeOrder(), (QVector<int>{0, 1, 3, 4, 2}));

    // A link's moment is where a click goes
    a.why.Select(3);
    ASSERT_EQ(a.connection.Pending("ttd/seek").size(), 1);
    EXPECT_EQ(a.connection.calls[a.connection.Pending("ttd/seek").first()].body.toObject().value("frame").toInteger(), 4000);
}

}  // namespace studio
