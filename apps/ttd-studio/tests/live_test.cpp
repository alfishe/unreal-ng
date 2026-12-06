// Live acceptance (plan docs/inprogress/2026-12-02-ttd-studio §10; A6, A7, A9): the studio's own models over a real
// WebSocket against an emulator holding the recording tools/verification/ttd-studio/live_acceptance.py makes, each
// answer checked against the emulator's verbs asked directly. Skipped unless UNREAL_STUDIO_LIVE_URL is set (the
// script sets it and runs only these tests).
//
// The recorded program (the script writes it at #8000; the addresses below are its):
//   #9000 "lives" = 5 at the start; in the frame the counter #9002 reaches 100, #8032 LD (#9000),A stores 0 there
//   (A = (#9001) - 5: a load and a subtraction, so the cause chain has links to follow);
//   in the frame the counter reaches 60, #8024 LDIR copies #0000-#07FF to #6000-#67FF.
#include "model/causechain.h"
#include "model/finder.h"
#include "model/memorymap.h"
#include "model/session.h"
#include "model/watches.h"
#include "net/connection.h"
#include "widgets/timelineview.h"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTest>
#include <QTimer>
#include <gtest/gtest.h>

#include <set>

namespace studio
{
namespace
{
constexpr int kLives = 0x9000;
constexpr int kBadWriter = 0x8032;
constexpr int kCopyFrom = 0x6000;
constexpr int kCopyTo = 0x67FF;
constexpr int kLdir = 0x8024;
constexpr int kWaitMs = 30000;

QString Env(const char* name)
{
    return qEnvironmentVariable(name);
}

/// The studio attached to the script's instance, the models it uses
struct Live
{
    StudioConnection connection;
    Session session{connection};
    Finder finder{session, connection};
    CauseChain why{session, connection};
    Watches watches{session, connection};
    MemoryMap memory{session, connection};

    Live()
    {
        session.SetPreferredInstance(Env("UNREAL_STUDIO_LIVE_INSTANCE"));
        connection.Start(Env("UNREAL_STUDIO_LIVE_URL"));
    }

    /// Attached, the position known (the recording stopped: the history is there)
    bool Ready()
    {
        return QTest::qWaitFor([this] { return session.Attached() && session.GetPosition().valid; }, kWaitMs);
    }

    /// One verb asked directly (no model): the answer's body, status in `status`
    QJsonValue Call(const QString& method, const QString& tail, const QJsonValue& body = {}, int* status = nullptr)
    {
        QJsonValue answer;
        int code = -1;
        connection.Call(method, session.Route(tail), body, [&](int s, const QJsonValue& b) {
            code = s;
            answer = b;
        });
        if (!QTest::qWaitFor([&] { return code >= 0; }, kWaitMs))
            code = 0;  // no answer: as not connected
        if (status != nullptr)
            *status = code;
        return answer;
    }

    /// The playhead there (the machine detached at that moment: at the first instruction boundary from it)
    bool SeekTo(qint64 frame, qint64 tinframe = 0)
    {
        session.SeekExact(frame, tinframe);
        return QTest::qWaitFor(
            [&] {
                const Position& p = session.GetPosition();
                return p.frame == frame && p.tinframe >= tinframe && p.state == QLatin1String("detached") &&
                       session.TargetFrame() == frame;
            },
            kWaitMs);
    }

    /// Where the playhead is (a failure's message)
    std::string Where()
    {
        const Position& p = session.GetPosition();
        return QStringLiteral("at %1:%2 (target %3), %4 .. %5, %6")
            .arg(p.frame)
            .arg(p.tinframe)
            .arg(session.TargetFrame())
            .arg(p.first)
            .arg(p.end)
            .arg(p.state)
            .toStdString();
    }

    /// A search through the studio's Finder, to its end
    bool Find(const FindQuery& query, Finder::Mode mode)
    {
        finder.Find(query, mode);
        return QTest::qWaitFor([&] { return !finder.Busy(); }, kWaitMs);
    }

    /// The byte at a frame's start, by memory-at (space cpu: the Z80 address as the CPU saw it then)
    int ByteAt(qint64 frame, int address)
    {
        const QJsonObject o = Call(QStringLiteral("POST"), QStringLiteral("ttd/memory-at"),
                                   QJsonObject{{"space", "cpu"}, {"frame", frame}, {"tinframe", 0}, {"offset", address}, {"length", 1}})
                                  .toObject();
        const QByteArray bytes = QByteArray::fromHex(o.value("hex").toString().toLatin1());
        return bytes.isEmpty() ? -1 : static_cast<unsigned char>(bytes[0]);
    }
};

bool Skip()
{
    return Env("UNREAL_STUDIO_LIVE_URL").isEmpty();
}

FindQuery LivesBecomeZero()
{
    FindQuery q;
    q.kind = QStringLiteral("mem");
    q.addr = QStringLiteral("#9000");
    q.cond = QStringLiteral("becomes");
    q.value = QStringLiteral("0");
    return q;
}
}  // namespace

// A6: Find Memory becomes 0 from the start puts the playhead on the write, as find-event answers it; Why after the write
// lists the links cause-chain gives for that byte and moment
TEST(TtdStudioLive, A6FindLandsOnTheWriteAndWhyListsTheVerbsLinks)
{
    if (Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set (tools/verification/ttd-studio/live_acceptance.py runs it)";
    Live live;
    ASSERT_TRUE(live.Ready());
    // The first whole frame (the recording began inside the first one)
    const qint64 start = live.session.GetPosition().first + 1;
    ASSERT_TRUE(live.SeekTo(start)) << live.Where();
    ASSERT_TRUE(live.Find(LivesBecomeZero(), Finder::Mode::Next)) << live.finder.Status().toStdString();
    ASSERT_GE(live.finder.Selected(), 0) << live.finder.Status().toStdString();
    const FoundHit hit = live.finder.Hits()[live.finder.Selected()];

    const QJsonObject direct =
        live.Call(QStringLiteral("GET"),
                  QStringLiteral("ttd/find-event?kind=mem&addr=%1&cond=becomes&value=0&order=first&limit=1&from_frame=%2")
                      .arg(kLives)
                      .arg(start))
            .toObject();
    const QVector<FoundHit> verb = ParseHits(direct);
    ASSERT_EQ(verb.size(), 1) << QJsonDocument(direct).toJson().toStdString();
    EXPECT_EQ(hit.frame, verb[0].frame);
    EXPECT_EQ(hit.tinframe, verb[0].tinframe);
    EXPECT_EQ(hit.pc, verb[0].pc);
    EXPECT_EQ(hit.pc, kBadWriter) << "the program's store";
    ASSERT_TRUE(QTest::qWaitFor(
        [&] { return live.session.GetPosition().frame == hit.frame && live.session.GetPosition().tinframe == hit.tinframe; },
        kWaitMs))
        << "the playhead on the hit";

    // Why this value? (the hit's instruction stepped, the chain asked after the write)
    WhyTarget target;
    target.addr = kLives;
    live.why.AskAfterInstruction(target, hit.frame, hit.tinframe);
    // The step goes first (no cause-chain call out yet): the links come with the chain's answer
    ASSERT_TRUE(QTest::qWaitFor([&] { return !live.why.Links().isEmpty() && !live.why.Busy(); }, kWaitMs))
        << live.why.Status().toStdString();
    const QVector<WhyLink>& links = live.why.Links();
    ASSERT_FALSE(links.isEmpty()) << live.why.Status().toStdString();
    // The moment after the write: where the machine stands after the step, the chain asked there
    const QJsonObject at =
        live.Call(QStringLiteral("GET"), QStringLiteral("ttd/position")).toObject().value("current").toObject();
    EXPECT_EQ(live.why.Target().frame, at.value("frame").toInteger());
    EXPECT_EQ(live.why.Target().tinframe, at.value("tinframe").toInteger());
    EXPECT_GT(at.value("frame").toInteger() * 100000 + at.value("tinframe").toInteger(), hit.frame * 100000 + hit.tinframe)
        << "past the write";
    const QJsonObject chain =
        live.Call(QStringLiteral("GET"), QStringLiteral("ttd/cause-chain?addr=%1&frame=%2&tinframe=%3")
                                             .arg(kLives)
                                             .arg(at.value("frame").toInteger())
                                             .arg(at.value("tinframe").toInteger()))
            .toObject();
    const QVector<WhyLink> expected = ParseLinks(chain);
    ASSERT_EQ(links.size(), expected.size()) << QJsonDocument(chain).toJson().toStdString();
    for (int i = 0; i < links.size(); ++i)
    {
        EXPECT_EQ(links[i].kind, expected[i].kind) << i;
        EXPECT_EQ(links[i].name, expected[i].name) << i;
        EXPECT_EQ(links[i].frame, expected[i].frame) << i;
        EXPECT_EQ(links[i].tinframe, expected[i].tinframe) << i;
        EXPECT_EQ(links[i].pc, expected[i].pc) << i;
    }
    EXPECT_EQ(links.first().pc, kBadWriter) << "the root is the store";
}

// A9: the memory block lights the copied range in the frames the copy wrote it (coverage scan written), and the
// band's Find from a lit cell's first frame lands on a write in that band
TEST(TtdStudioLive, A9TheMapLightsTheCopyAndItsFindLandsOnTheWrite)
{
    if (Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    Live live;
    ASSERT_TRUE(live.Ready());
    const qint64 first = live.session.GetPosition().first;
    const qint64 last = live.session.GetPosition().end - 1;
    // The view's saved choices are the test's: attached after the grid came, it keeps it
    QSettings().setValue(QStringLiteral("timeline/memory/space"), QStringLiteral("cpu"));
    QSettings().setValue(QStringLiteral("timeline/memory/rows"), 64);
    live.memory.SetSpace(QStringLiteral("cpu"));
    live.memory.SetRows(64);  // 1 KB bands: #6000-#63FF and #6400-#67FF
    live.memory.Want(first, last, static_cast<int>(last - first + 1));
    ASSERT_TRUE(QTest::qWaitFor([&] { return live.memory.Grid().Valid() && !live.memory.Busy(); }, kWaitMs))
        << live.memory.LastError().toStdString() << " / " << live.memory.Waiting().toStdString() << " / "
        << live.memory.Requests() << " calls, " << live.Where();
    const MemoryGrid grid = live.memory.Grid();  // a copy: the view must not drop it
    ASSERT_EQ(grid.space, "cpu");
    ASSERT_EQ(grid.bucket, 1) << "a column per frame";

    const QJsonObject scan =
        live.Call(QStringLiteral("GET"), QStringLiteral("ttd/coverage/scan?kind=written&addr_from=%1&addr_to=%2&limit=10000")
                                             .arg(kCopyFrom)
                                             .arg(kCopyTo))
            .toObject();
    std::set<qint64> written;
    for (const QJsonValue& f : scan.value("frames").toArray())
        written.insert(f.toInteger());
    ASSERT_FALSE(written.empty()) << QJsonDocument(scan).toJson().toStdString();

    int copyRow = -1;
    for (int r = 0; r < grid.rows.size(); ++r)
    {
        if (grid.rows[r].from > static_cast<quint32>(kCopyTo) || grid.rows[r].to < static_cast<quint32>(kCopyFrom))
            continue;
        copyRow = copyRow < 0 ? r : copyRow;
        std::set<qint64> lit;
        for (int c = 0; c < grid.columns; ++c)
            if (grid.Cell(MemoryGrid::kWritten, r, c) > 0)
                lit.insert(grid.from + c * grid.bucket);
        EXPECT_EQ(lit, written) << "band " << grid.rows[r].label.toStdString() << ": lit where the copy wrote";
    }
    ASSERT_GE(copyRow, 0);

    // The band's Find, from the first lit cell's frame: the write of its first byte by the copy
    TimelineView view(live.session);
    view.SetMemoryMap(&live.memory);
    ASSERT_EQ(live.memory.Grid().rows.size(), grid.rows.size()) << "the view kept the grid";
    const QVector<FindQuery> searches = view.BandSearches(copyRow);
    ASSERT_FALSE(searches.isEmpty());
    ASSERT_EQ(searches[0].kind, "mem");
    const qint64 cell = *written.begin();
    ASSERT_TRUE(live.SeekTo(cell)) << live.Where();
    ASSERT_TRUE(live.Find(searches[0], Finder::Mode::Next));
    ASSERT_GE(live.finder.Selected(), 0) << live.finder.Status().toStdString();
    const FoundHit& hit = live.finder.Hits()[live.finder.Selected()];
    EXPECT_EQ(hit.frame, cell) << "in the lit cell's frame";
    EXPECT_EQ(hit.pc, kLdir) << "by the copy";
}

// A7: a watch track on the variable changes exactly where memory-at says it does, its value at sampled frames equals
// memory-at's, a click on a change lands on the write, and the list survives dump + load and is what the verb lists
TEST(TtdStudioLive, A7AWatchFollowsMemoryAtAndSurvivesDumpAndLoad)
{
    if (Skip())
        GTEST_SKIP() << "UNREAL_STUDIO_LIVE_URL not set";
    Live live;
    ASSERT_TRUE(live.Ready());
    live.Call(QStringLiteral("PUT"), QStringLiteral("ttd/watches"), QJsonObject{{"watches", QJsonArray()}});
    WatchDef lives;
    lives.name = QStringLiteral("lives");
    lives.address = kLives;
    live.watches.Add(lives);
    ASSERT_TRUE(QTest::qWaitFor(
        [&] { return live.watches.List().size() == 1 && live.watches.Series().size() == 1 && !live.watches.Series()[0].frames.isEmpty(); },
        kWaitMs))
        << live.watches.Error().toStdString();

    // Every frame of the lineage by memory-at: where the byte changes and what it is
    const qint64 first = live.session.GetPosition().first + 1;  // the first whole frame
    const qint64 end = live.session.GetPosition().end;
    QVector<qint64> changes;
    int previous = -1;
    int compared = 0;
    for (qint64 f = first; f < end; ++f)
    {
        const int b = live.ByteAt(f, kLives);
        ASSERT_GE(b, 0) << "memory-at at " << f;
        if (previous >= 0 && b != previous)
            changes.append(f);
        previous = b;
        qint64 shown = -1;
        if (live.watches.ValueAt(0, f, shown))
        {
            EXPECT_EQ(shown, b) << "the track's value at F " << f;
            ++compared;
        }
    }
    EXPECT_GT(compared, 0);
    ASSERT_FALSE(changes.isEmpty()) << "the program changes lives";
    const WatchSeries& s = live.watches.Series()[0];
    QVector<qint64> trackChanges;
    for (int i = 1; i < s.frames.size(); ++i)
        if (s.frames[i] > first)
            trackChanges.append(s.frames[i]);
    EXPECT_EQ(trackChanges, changes) << "the track's changes are memory-at's";

    // A click on the bad change: the playhead to the frame before, Find Memory changed (exact) from there (GoToWrite)
    const qint64 bad = changes.last();
    ASSERT_TRUE(live.SeekTo(bad - 1)) << live.Where();
    FindQuery changed;
    changed.addr = QStringLiteral("#9000");
    changed.exact = true;
    ASSERT_TRUE(live.Find(changed, Finder::Mode::Next));
    ASSERT_GE(live.finder.Selected(), 0) << live.finder.Status().toStdString();
    EXPECT_EQ(live.finder.Hits()[live.finder.Selected()].frame, bad - 1) << "written in the frame before the value shows";
    EXPECT_EQ(live.finder.Hits()[live.finder.Selected()].pc, kBadWriter);

    // dump + load: the list comes back with the recording, as the verb (and so MCP) lists it
    const QString path = Env("UNREAL_STUDIO_LIVE_SCRATCH") + QStringLiteral("/a7.ttd");
    int status = 0;
    live.Call(QStringLiteral("POST"), QStringLiteral("ttd/dump"), QJsonObject{{"path", path}}, &status);
    ASSERT_EQ(status, 200) << path.toStdString();
    live.Call(QStringLiteral("PUT"), QStringLiteral("ttd/watches"), QJsonObject{{"watches", QJsonArray()}});
    ASSERT_TRUE(QTest::qWaitFor([&] { return live.watches.List().isEmpty(); }, kWaitMs)) << "the studio follows a clear";
    live.Call(QStringLiteral("POST"), QStringLiteral("ttd/load"), QJsonObject{{"path", path}}, &status);
    ASSERT_EQ(status, 200);
    ASSERT_TRUE(QTest::qWaitFor([&] { return live.watches.List().size() == 1; }, kWaitMs)) << "the loaded list in the studio";
    EXPECT_EQ(live.watches.List()[0].name, "lives");
    const QJsonArray listed = live.Call(QStringLiteral("GET"), QStringLiteral("ttd/watches")).toObject().value("watches").toArray();
    ASSERT_EQ(listed.size(), 1);
    EXPECT_EQ(listed[0].toObject().value("name").toString(), "lives");
}

}  // namespace studio
