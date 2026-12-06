// The timeline's blocks are kept as pictures between repaints (R7a): after every kind of change a repaint shows what
// drawing the blocks afresh shows, pixel for pixel (the same render path, so the compare is exact): the models'
// answers, the playhead under the Watches block, the history's end, a zoom, a fold, the theme, the width, the scale.
#include "fakeconnection.h"
#include "model/activity.h"
#include "model/memorymap.h"
#include "model/session.h"
#include "model/watches.h"
#include "widgets/theme.h"
#include "widgets/timelineview.h"

#include <QImage>
#include <algorithm>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionAt(qint64 frame, qint64 end = 1000)
{
    return QJsonObject{{"frame", frame},      {"tinframe", 0},   {"first", 0},     {"end", end},
                       {"state", "detached"}, {"history", true}, {"paused", true}, {"fps", 50.0},
                       {"branch", QJsonObject{{"id", 0}}}};
}

QJsonObject Facts(qint64 from, qint64 to, int out, int ram, const QJsonArray& tags = {})
{
    return QJsonObject{{"frame_start", from}, {"frame_end", to},     {"tags", tags},
                       {"out", out},          {"in", 2},             {"ram_pieces", ram},
                       {"screen_frames", 1},  {"devices", QJsonArray{QJsonObject{{"device", 1}, {"in", 0}, {"out", out / 2}}}}};
}

/// The phases and the counters' buckets; `scale` changes every value (a later answer that differs)
QJsonObject Timeline(int scale)
{
    QJsonArray buckets;
    for (int i = 0; i < 20; ++i)
        buckets.append(Facts(i * 50, i * 50 + 49, (i * 7 * scale) % 40, (i * 3 + scale) % 9));
    return QJsonObject{{"from_frame", 0},
                       {"to_frame", 999},
                       {"devices", QJsonArray{QJsonObject{{"name", "ULA"}}, QJsonObject{{"name", "AY"}}}},
                       {"phases", QJsonArray{Facts(0, 399, 1, 1, QJsonArray{"tape"}), Facts(400, 999, 1, 1, QJsonArray{"sound"})}},
                       {"buckets", buckets},
                       {"missing", QJsonArray{}}};
}

/// The Memory block's grid: a band of RAM 5 written, the ROM executed; `scale` moves the writes
QJsonObject Grid(int scale)
{
    const QJsonArray rows{QJsonObject{{"page", 5}, {"from", 0}, {"to", 0x1FFF}, {"label", "RAM 5 +#0000-#1FFF"}},
                          QJsonObject{{"page", "rom"}, {"from", 0}, {"to", 0x1FFF}, {"label", "ROM +#0000-#1FFF"}}};
    QJsonArray written;
    for (int c = 0; c < 8; ++c)
        written.append((c + scale) % 4 == 0 ? 7 : 0);
    const QJsonObject grid{{"written", QJsonArray{written, QJsonArray{}}},
                           {"executed", QJsonArray{QJsonArray{}, QJsonArray{3, 3, 4, 3, 3, 3, 4, 3}}}};
    return QJsonObject{{"from_frame", 0},   {"to_frame", 999},    {"bucket_size", 125},
                       {"columns", 8},      {"space", "ram"},     {"covered", true},
                       {"covered_from", 0}, {"covered_to", 999},  {"unmapped_frames", 0},
                       {"rows", rows},      {"grid", grid},       {"max", QJsonObject{{"written", 7}, {"executed", 4}}}};
}

QJsonObject WatchList()
{
    const QJsonObject lives{{"name", "lives"},  {"space", "cpu"},       {"address", 0x9000}, {"size", 1},
                            {"signed", false},  {"format", "dec"},      {"view", "values"},  {"range", "cpu:0x9000:1"},
                            {"page", QJsonValue()}};
    return QJsonObject{{"watches", QJsonArray{lives}}, {"count", 1}, {"max", 16}, {"revision", 1}};
}

/// The lives byte: 5 until frame 300, 4 until 700, then 3 (the value at the playhead differs across the history)
QJsonObject Series()
{
    QJsonArray rows;
    for (qint64 f = 0; f <= 1000; f += 50)
    {
        QJsonArray data;
        data.append(QJsonArray{f < 300 ? 5 : f < 700 ? 4 : 3});
        rows.append(QJsonObject{{"frame", f}, {"data", data}});
    }
    return QJsonObject{{"rows", rows}, {"first_frame", 0}, {"last_frame", 1000}, {"truncated", false}};
}

/// A trunk and a branch forked from it (two lanes: the header column with the watch's value at the playhead)
QJsonObject Branches()
{
    const auto row = [](int id, int parent, qint64 fork, qint64 end, bool active) {
        return QJsonObject{{"id", id},
                           {"parent", parent < 0 ? QJsonValue() : QJsonValue(parent)},
                           {"name", QStringLiteral("b%1").arg(id)},
                           {"fork", fork < 0 ? QJsonValue() : QJsonValue(QJsonObject{{"frame", fork}})},
                           {"end", QJsonObject{{"frame", end}}},
                           {"length", end - std::max<qint64>(0, fork)},
                           {"active", active}};
    };
    return QJsonObject{{"branches", QJsonArray{row(0, -1, -1, 1000, true), row(1, 0, 600, 900, false)}}};
}

struct Window
{
    test::FakeConnection connection;
    Session session{connection};
    Activity activity{session, connection};
    MemoryMap memory{session, connection};
    Watches watches{session, connection};
    TimelineView view{session, nullptr, &activity};
    int answers = 1;  // the scale of the next timeline / grid answers

    Window()
    {
        QSettings().clear();  // the views remember blocks, counters and kinds: start as every test does, empty
        theme::ApplyTheme(theme::Mode::Dark);  // the tokens set (the window does it at start): text drawn visible
        view.SetMemoryMap(&memory);
        view.SetWatches(&watches);
        for (const TimelineView::Block b : {TimelineView::Block::Input, TimelineView::Block::Phases,
                                            TimelineView::Block::Watches, TimelineView::Block::Counters,
                                            TimelineView::Block::Memory})
        {
            view.SetBlockShown(b, true);
            view.SetBlockFolded(b, false);
        }
        view.SetExpanded(true);
        view.resize(1400, 900);
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, Branches());
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        Move(400);
        view.FitAll();
        Pump();
    }

    ~Window() { QSettings().clear(); }  // the counters and folds chosen here would be the next test's defaults

    /// The position topic says the playhead is at `frame`
    void Move(qint64 frame, qint64 end = 1000)
    {
        QSignalSpy changed(&session, &Session::changed);
        connection.Push("ttd.position", kId, PositionAt(frame, end));
        changed.wait(200);
    }

    /// Answers whatever the models ask until they ask nothing more for a settle period
    void Pump()
    {
        int quiet = 0;
        while (quiet < 3)
        {
            QTest::qWait(Activity::kSettleMs / 2);
            bool any = false;
            any |= connection.Answer("ttd/timeline", 200, Timeline(answers));
            any |= connection.Answer("ttd/activity", 200, Grid(answers));
            any |= connection.Answer("ttd/watches", 200, WatchList());
            any |= connection.Answer("ttd/memory-series", 200, Series());
            any |= connection.Answer("ttd/branches", 200, Branches());
            any |= connection.Answer("ttd/inputs", 200, QJsonObject{{"spans", QJsonArray{}}});
            any |= connection.Answer("ttd/markers", 200, QJsonObject{{"markers", QJsonArray{}}});
            quiet = any ? 0 : quiet + 1;
        }
    }

    QImage Render(qreal dpr = 1.0)
    {
        QImage image(view.size() * dpr, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        view.render(&image);
        return image;
    }

    /// The repaint as the view keeps it against the blocks drawn again
    ::testing::AssertionResult SameAsFresh(const char* what, qreal dpr = 1.0)
    {
        const QImage kept = Render(dpr);
        view.InvalidateBlocks();
        const QImage fresh = Render(dpr);
        if (kept == fresh)
            return ::testing::AssertionSuccess();
        int differ = 0;
        for (int y = 0; y < kept.height(); ++y)
            for (int x = 0; x < kept.width(); ++x)
                differ += kept.pixel(x, y) != fresh.pixel(x, y) ? 1 : 0;
        return ::testing::AssertionFailure() << what << ": " << differ << " pixels differ from the blocks drawn again";
    }
};
}  // namespace

TEST(TtdStudioTimelineBlocks, ARepaintAfterEveryKindOfChangeShowsWhatDrawingAfreshShows)
{
    Window w;
    ASSERT_FALSE(w.view.BlockRect(TimelineView::Block::Counters).isEmpty());
    ASSERT_FALSE(w.view.BlockRect(TimelineView::Block::Memory).isEmpty());
    ASSERT_EQ(w.watches.List().size(), 1);
    ASSERT_EQ(w.session.Branches().size(), 2) << "two lanes: the header column shows the watch's value";
    qint64 value = 0;
    ASSERT_TRUE(w.watches.ValueAt(0, 400, value) && value == 4) << "the series read";
    EXPECT_TRUE(w.SameAsFresh("first paint"));
    EXPECT_TRUE(w.SameAsFresh("a repaint with nothing changed"));

    // The playhead alone moves: the watch's value at it changes (4 -> 5)
    const QImage before = w.Render();
    w.Move(200);
    EXPECT_NE(w.Render(), before) << "the playhead moved";
    EXPECT_TRUE(w.SameAsFresh("the playhead moved"));
    w.Move(250);  // the value stays 5 (a play: the Watches picture is kept, the playhead drawn over it)
    EXPECT_TRUE(w.SameAsFresh("the playhead moved, the values not"));

    // The models answer something else (a zoom asks again; the answers differ)
    w.answers = 2;
    w.view.ZoomBy(2.0);
    EXPECT_TRUE(w.SameAsFresh("zoomed, the old answers drawn at the new scale"));
    w.Pump();
    EXPECT_TRUE(w.SameAsFresh("a zoom and new answers"));
    w.view.FitAll();
    w.Pump();
    EXPECT_TRUE(w.SameAsFresh("fitted"));

    w.view.SetBlockFolded(TimelineView::Block::Counters, true);
    EXPECT_TRUE(w.SameAsFresh("the counters folded"));
    w.view.SetBlockFolded(TimelineView::Block::Counters, false);
    w.Pump();
    EXPECT_TRUE(w.SameAsFresh("the counters opened"));
    w.view.SetCounters(QStringList{"out", "ram_pieces"});
    EXPECT_TRUE(w.SameAsFresh("other counters chosen"));
    w.view.SetMemoryKinds(0x1);
    EXPECT_TRUE(w.SameAsFresh("the memory kinds changed"));

    // The history grows (a recording's end), the theme switches, the width and the scale change
    w.Move(200, 1200);
    EXPECT_TRUE(w.SameAsFresh("the history's end moved, nothing read yet"));
    w.Pump();
    EXPECT_TRUE(w.SameAsFresh("the history's end moved"));
    theme::ApplyTheme(theme::Mode::Light);
    EXPECT_TRUE(w.SameAsFresh("the theme switched (no restyle call)"));
    theme::ApplyTheme(theme::Mode::Dark);
    w.view.resize(1000, 900);
    w.Pump();
    EXPECT_TRUE(w.SameAsFresh("narrower"));
    EXPECT_TRUE(w.SameAsFresh("at 2x", 2.0));
    EXPECT_TRUE(w.SameAsFresh("back at 1x"));
}

}  // namespace studio
