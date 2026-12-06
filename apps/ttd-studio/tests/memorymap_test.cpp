// The Memory block (README §7.6): the activity verb's grid parsed, the calls MemoryMap makes (only while the block is
// shown, never while recording or playing, one in flight, again for another space), and the block in the view.
#include "fakeconnection.h"
#include "model/memorymap.h"
#include "model/session.h"
#include "widgets/timelineview.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QApplication>
#include <QTest>
#include <QWheelEvent>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionAt(const QString& state = QStringLiteral("detached"))
{
    return QJsonObject{{"frame", 500}, {"tinframe", 0}, {"first", 0}, {"end", 1000}, {"state", state},
                       {"history", true}, {"paused", true}, {"fps", 50.0}, {"branch", QJsonObject{{"id", 0}}}};
}

/// Two pages of two bands, four columns: page 5 written in column 1, the ROM executed everywhere
QJsonObject GridBody()
{
    const QJsonArray rows{QJsonObject{{"page", 5}, {"from", 0}, {"to", 0x1FFF}, {"label", "RAM 5 +#0000-#1FFF"}},
                          QJsonObject{{"page", 5}, {"from", 0x2000}, {"to", 0x3FFF}, {"label", "RAM 5 +#2000-#3FFF"}},
                          QJsonObject{{"page", "rom"}, {"from", 0}, {"to", 0x1FFF}, {"label", "ROM +#0000-#1FFF"}},
                          QJsonObject{{"page", "rom"}, {"from", 0x2000}, {"to", 0x3FFF}, {"label", "ROM +#2000-#3FFF"}}};
    const QJsonObject grid{
        {"written", QJsonArray{QJsonArray{0, 7, 0, 0}, QJsonArray{}, QJsonArray{}, QJsonArray{}}},
        {"executed", QJsonArray{QJsonArray{}, QJsonArray{}, QJsonArray{3, 3, 4, 3}, QJsonArray{}}}};
    return QJsonObject{{"from_frame", 100}, {"to_frame", 499},    {"bucket_size", 100},
                       {"columns", 4},      {"space", "ram"},     {"covered", true},
                       {"covered_from", 0}, {"covered_to", 999},  {"unmapped_frames", 0},
                       {"rows", rows},      {"grid", grid},       {"max", QJsonObject{{"written", 7}, {"executed", 4}}}};
}

struct Attached
{
    test::FakeConnection connection;
    Session session{connection};
    MemoryMap memory{session, connection};

    Attached()
    {
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        connection.Push("ttd.position", kId, PositionAt());
        Tick();
    }

    void Tick()
    {
        QSignalSpy changed(&session, &Session::changed);
        changed.wait(200);
    }

    QVector<int> Calls() const
    {
        return connection.Pending("ttd/activity");
    }
};
}  // namespace

TEST(TtdStudioMemoryMap, TheAnswerParsesRowsPagesAndSparseRows)
{
    const MemoryGrid g = ParseActivity(GridBody());
    ASSERT_TRUE(g.Valid());
    EXPECT_EQ(g.space, "ram");
    EXPECT_EQ(g.bucket, 100);
    ASSERT_EQ(g.rows.size(), 4);
    EXPECT_EQ(g.rows[0].page, 5);
    EXPECT_EQ(g.rows[2].page, MemoryGrid::kRomPage);
    EXPECT_EQ(g.rows[1].from, 0x2000u);
    EXPECT_EQ(g.Cell(MemoryGrid::kWritten, 0, 1), 7u);
    EXPECT_EQ(g.Cell(MemoryGrid::kWritten, 3, 1), 0u) << "an empty list is a row of zeros";
    EXPECT_EQ(g.Cell(MemoryGrid::kExecuted, 2, 2), 4u);
    EXPECT_TRUE(g.cells[MemoryGrid::kRead].isEmpty()) << "a kind not answered";
    EXPECT_EQ(g.Cell(MemoryGrid::kRead, 0, 0), 0u);
    EXPECT_EQ(g.max[MemoryGrid::kWritten], 7u);
    EXPECT_FALSE(ParseActivity(QJsonObject{{"message", "no recorded history"}}).Valid());
}

TEST(TtdStudioMemoryMap, AsksOnlyWhileShownAndStillAndAgainForAnotherSpace)
{
    Attached a;
    EXPECT_TRUE(a.Calls().isEmpty()) << "hidden: nothing asked";
    a.memory.Want(100, 299, 100);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.Calls().isEmpty(); }, 1000)) << "asked once the window settles";
    ASSERT_EQ(a.Calls().size(), 1);
    // The view and the page after it, at the view's resolution, the rows chosen
    const QString path = a.connection.calls[a.Calls()[0]].path;
    EXPECT_TRUE(path.contains("from_frame=100&to_frame=499&columns=200&rows=32&page_rows=8")) << path.toStdString();
    EXPECT_FALSE(path.contains("space=")) << "auto: the verb picks";
    const int answers = a.memory.Answers();
    ASSERT_TRUE(a.connection.Answer("ttd/activity", 200, GridBody()));
    EXPECT_TRUE(a.memory.Grid().Valid());
    EXPECT_EQ(a.memory.Answers(), answers + 1) << "a picture drawn while the call was out is stale now";

    // A pan inside what came: nothing more
    const int sent = a.memory.Requests();
    a.memory.Want(150, 349, 100);
    QTest::qWait(MemoryMap::kSettleMs + 50);
    EXPECT_EQ(a.memory.Requests(), sent);

    // Another space: the grid goes and the window is asked again with it
    a.memory.SetSpace(QStringLiteral("cpu"));
    EXPECT_FALSE(a.memory.Grid().Valid());
    ASSERT_EQ(a.Calls().size(), 1);
    EXPECT_TRUE(a.connection.calls[a.Calls()[0]].path.contains("&space=cpu"));
}

TEST(TtdStudioMemoryMap, APlayAsksForThePageItTurnsToAndARecordingWaits)
{
    Attached a;
    a.memory.Want(100, 199, 100);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.Calls().isEmpty(); }, 1000));
    // Standing: the view and the page after it
    EXPECT_TRUE(a.connection.calls[a.Calls()[0]].path.contains("from_frame=100&to_frame=299&"));
    ASSERT_TRUE(a.connection.Answer("ttd/activity", 200, GridBody()));

    // Playing, the view turned to the page that came: the one after it is asked before the play gets there
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    a.Tick();
    EXPECT_EQ(a.memory.Waiting(), "");
    a.memory.Want(200, 299, 100);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.Calls().isEmpty(); }, 1000)) << "the map follows a play";
    EXPECT_TRUE(a.connection.calls[a.Calls()[0]].path.contains("from_frame=200&to_frame=399&"))
        << a.connection.calls[a.Calls()[0]].path.toStdString();
    ASSERT_TRUE(a.connection.Answer("ttd/activity", 200, GridBody()));

    // Recording: the index grows, nothing asked until a pause
    QJsonObject recording = PositionAt(QStringLiteral("recording"));
    a.connection.Push("ttd.position", kId, recording);
    a.Tick();
    a.memory.Want(600, 699, 100);
    QTest::qWait(MemoryMap::kSettleMs + 50);
    EXPECT_TRUE(a.Calls().isEmpty());
    EXPECT_EQ(a.memory.Waiting(), "recording: read after a pause");
}

TEST(TtdStudioMemoryMap, TheBlockDrawsTheGridAndNamesTheCellUnderThePointer)
{
    Attached a;
    TimelineView view(a.session);
    view.resize(1200, 700);
    view.SetMemoryMap(&a.memory);
    view.SetExpanded(true);
    view.SetBlockShown(TimelineView::Block::Memory, true);
    view.SetBlockFolded(TimelineView::Block::Memory, false);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.Calls().isEmpty(); }, 1000));
    ASSERT_TRUE(a.connection.Answer("ttd/activity", 200, GridBody()));
    const QRectF block = view.BlockRect(TimelineView::Block::Memory);
    ASSERT_FALSE(block.isEmpty());
    EXPECT_GT(block.height(), 4 * 2.0) << "a row per band";
    // Nothing above the grid's first row nor left of the header
    EXPECT_EQ(view.MemoryHit(QPointF(10, block.top() + 30)), qMakePair(-1, -1));
    view.grab();  // paints without a fault
}

TEST(TtdStudioMemoryMap, ABandOffersAFindOverIt)
{
    Attached a;
    TimelineView view(a.session);
    view.SetMemoryMap(&a.memory);
    view.SetExpanded(true);
    view.SetBlockShown(TimelineView::Block::Memory, true);
    view.SetBlockFolded(TimelineView::Block::Memory, false);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.Calls().isEmpty(); }, 1000));
    ASSERT_TRUE(a.connection.Answer("ttd/activity", 200, GridBody()));

    // A RAM page's band: its first byte changing in that page; no code search (code is found by the CPU address)
    const QVector<FindQuery> page = view.BandSearches(1);
    ASSERT_EQ(page.size(), 1);
    EXPECT_EQ(page[0].kind, "mem");
    EXPECT_EQ(page[0].addr, "#2000");
    EXPECT_EQ(page[0].page, "5");
    EXPECT_EQ(page[0].cond, "changed");
    EXPECT_TRUE(page[0].exact) << "the write itself, with its instruction";
    // A ROM band: code run in it, no change
    const QVector<FindQuery> rom = view.BandSearches(2);
    ASSERT_EQ(rom.size(), 1);
    EXPECT_EQ(rom[0].kind, "exec");
    EXPECT_EQ(rom[0].addr, "#0000");
    EXPECT_EQ(rom[0].addrTo, "#1FFF");
    EXPECT_EQ(rom[0].page, "rom");
    EXPECT_TRUE(view.BandSearches(9).isEmpty());
}

TEST(TtdStudioMemoryMap, CtrlWheelOverTheMapDoublesOrHalvesTheBands)
{
    Attached a;
    TimelineView view(a.session);
    view.resize(1200, 700);
    view.SetMemoryMap(&a.memory);
    view.SetExpanded(true);
    view.SetBlockShown(TimelineView::Block::Memory, true);
    view.SetBlockFolded(TimelineView::Block::Memory, false);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.Calls().isEmpty(); }, 1000));
    ASSERT_TRUE(a.connection.Answer("ttd/activity", 200, GridBody()));  // the space ram: bands per page
    const QRectF block = view.BlockRect(TimelineView::Block::Memory);
    ASSERT_FALSE(block.isEmpty());
    a.memory.SetPageRows(8);
    const QPointF at(600, block.top() + TimelineView::kBlockTitle + 6);
    const auto wheel = [&](int angle, Qt::KeyboardModifiers modifiers) {
        QWheelEvent e(at, view.mapToGlobal(at), QPoint(), QPoint(0, angle), Qt::NoButton, modifiers, Qt::NoScrollPhase,
                      false);
        QApplication::sendEvent(&view, &e);
    };
    wheel(120, Qt::ControlModifier);
    EXPECT_EQ(a.memory.PageRows(), 16);
    wheel(60, Qt::ControlModifier);
    EXPECT_EQ(a.memory.PageRows(), 16) << "half a notch: not yet";
    wheel(60, Qt::ControlModifier);
    EXPECT_EQ(a.memory.PageRows(), 32);
    wheel(120, Qt::ControlModifier);
    EXPECT_EQ(a.memory.PageRows(), TimelineView::kMaxPageBands) << "at most";
    wheel(-240, Qt::ControlModifier);
    EXPECT_EQ(a.memory.PageRows(), 8);
    const int rows = a.memory.Rows();
    wheel(120, Qt::NoModifier);
    EXPECT_EQ(a.memory.PageRows(), 8) << "the wheel alone zooms the time";
    EXPECT_EQ(a.memory.Rows(), rows) << "the CPU's bands stay";
    EXPECT_TRUE(view.StepMemoryBands(-10));
    EXPECT_EQ(a.memory.PageRows(), TimelineView::kMinPageBands);
}

}  // namespace studio
