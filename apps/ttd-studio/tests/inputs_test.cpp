#include "fakeconnection.h"
#include "model/causechain.h"
#include "model/finder.h"
#include "model/inputs.h"
#include "model/session.h"
#include "widgets/timelineview.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>
#include <QUrlQuery>
#include <gtest/gtest.h>

#include <algorithm>
#include <utility>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject Span(const QString& device, const QString& control, qint64 from, qint64 to)
{
    QJsonObject o{{"device", device}, {"control", control}, {"from", QJsonObject{{"frame", from}, {"tinframe", 7}}}};
    if (to < 0)
        o["held"] = true;
    else
        o["to"] = QJsonObject{{"frame", to}, {"tinframe", 9}};
    return o;
}

QJsonObject PositionAt(int branch, const QString& state = QStringLiteral("detached"), qint64 end = 1000)
{
    return QJsonObject{{"frame", 500}, {"tinframe", 0}, {"first", 0}, {"end", end}, {"state", state},
                       {"history", true}, {"paused", true}, {"fps", 50.0}, {"branch", QJsonObject{{"id", branch}}}};
}

/// A session attached to kId on branch 0 with a history 0..1000; the input read is left pending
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
        connection.Push("ttd.position", kId, PositionAt(0));
    }
};
}  // namespace

TEST(TtdStudioInputs, SpansParseTimeSortedAndHeldOnesHaveNoEnd)
{
    const QVector<InputSpan> spans = ParseInputSpans(QJsonObject{
        {"spans", QJsonArray{Span("kempston", "fire", 30, -1), Span("keyboard", "Q", 10, 20), QJsonObject{}}}});
    ASSERT_EQ(spans.size(), 2) << "a span without a device or control is dropped";
    EXPECT_EQ(spans[0].control, "Q");
    EXPECT_EQ(spans[0].from, 10);
    EXPECT_EQ(spans[0].fromT, 7);
    EXPECT_EQ(spans[0].to, 20);
    EXPECT_EQ(spans[0].toT, 9);
    EXPECT_FALSE(spans[0].held);
    EXPECT_EQ(spans[1].device, "kempston");
    EXPECT_TRUE(spans[1].held);
}

TEST(TtdStudioInputs, OneRowPerDeviceTheZxKeyboardFirstAndTheRestShareTheLastRow)
{
    QJsonArray list{Span("kempston", "fire", 1, 5), Span("keyboard", "Q", 2, 3), Span("keyboard", "SPACE", 4, 6),
                    Span("keyboard", "Q", 8, 9),    Span("mouse", "left", 10, 11)};
    const QVector<InputSpan> spans = ParseInputSpans(QJsonObject{{"spans", list}});
    const QVector<InputRow> rows = InputRows(spans, 8);
    ASSERT_EQ(rows.size(), 3);
    EXPECT_EQ(rows[0].label, "keyboard");
    EXPECT_EQ(rows[0].spans, (QVector<int>{1, 2, 3})) << "every key of the keyboard on its row";
    EXPECT_EQ(rows[1].label, "kempston");
    EXPECT_EQ(rows[2].label, "mouse");

    const QVector<InputRow> cut = InputRows(spans, 2);
    ASSERT_EQ(cut.size(), 2);
    EXPECT_TRUE(cut[1].others);
    EXPECT_EQ(cut[1].label, "+2 more");
    EXPECT_EQ(cut[1].spans, (QVector<int>{0, 4})) << "kempston fire and mouse left, time-sorted";
}

TEST(TtdStudioInputs, OverlappingHoldsOfARowAreOneClipNamingItsControls)
{
    // CAPS held while L is pressed (a chord), then O alone; the last key still held runs to the end
    QJsonArray list{Span("keyboard", "CAPS", 10, 30), Span("keyboard", "L", 20, 25), Span("keyboard", "CAPS", 22, 28),
                    Span("keyboard", "O", 40, 45), Span("keyboard", "D", 60, -1)};
    const QVector<InputSpan> spans = ParseInputSpans(QJsonObject{{"spans", list}});
    const QVector<InputRow> rows = InputRows(spans, 8);
    ASSERT_EQ(rows.size(), 1);
    const QVector<InputRun> runs = InputRuns(spans, rows[0], 100);
    ASSERT_EQ(runs.size(), 3);
    EXPECT_EQ(runs[0].from, 10);
    EXPECT_EQ(runs[0].to, 30);
    EXPECT_EQ(InputRunLabel(spans, runs[0], false), "CAPS L") << "each control once, in the order of press";
    EXPECT_EQ(InputRunLabel(spans, runs[1], true), "keyboard O");
    EXPECT_EQ(runs[2].to, 100) << "a hold still down runs to the end";
}

TEST(TtdStudioInputs, TheTrackIsReadForTheLineageAgainOnASwitchAStopAndWhileRecordingGrows)
{
    Attached a;
    ASSERT_EQ(a.connection.Pending("ttd/inputs?").size(), 1);
    const QString path = a.connection.calls[a.connection.Pending("ttd/inputs?").first()].path;
    EXPECT_TRUE(path.contains("limit=100000")) << path.toStdString();
    EXPECT_TRUE(path.contains("kinds=key%2C")) << "the hold kinds only: " << path.toStdString();
    EXPECT_FALSE(path.contains("branch=")) << "the active lineage";
    ASSERT_TRUE(a.connection.Answer("ttd/inputs?", 200,
                                    QJsonObject{{"spans", QJsonArray{Span("keyboard", "Q", 10, 20)}}, {"more_spans", true}}));
    ASSERT_EQ(a.session.InputSpans().size(), 1);
    EXPECT_TRUE(a.session.InputsCut());

    const int reads = a.connection.Count("ttd/inputs?");
    a.connection.Push("ttd.position", kId, PositionAt(0));
    EXPECT_EQ(a.connection.Count("ttd/inputs?"), reads) << "the same lineage: not read again";
    a.connection.Push("ttd.position", kId, PositionAt(2));
    EXPECT_EQ(a.connection.Count("ttd/inputs?"), reads + 1) << "another branch";
    // A second change while that read is out: one more read once it answers, not two at once
    a.connection.Push("ttd.position", kId, PositionAt(2, "recording", 1000));
    EXPECT_EQ(a.connection.Pending("ttd/inputs?").size(), 1);
    ASSERT_TRUE(a.connection.Answer("ttd/inputs?", 200, QJsonObject{{"spans", QJsonArray{}}}));
    EXPECT_EQ(a.connection.Pending("ttd/inputs?").size(), 1);
    ASSERT_TRUE(a.connection.Answer("ttd/inputs?", 200, QJsonObject{{"spans", QJsonArray{}}}));
    EXPECT_TRUE(a.session.InputSpans().isEmpty());

    const int recording = a.connection.Count("ttd/inputs?");
    a.connection.Push("ttd.position", kId, PositionAt(2, "recording", 1000 + Session::kInputsEveryFrames - 1));
    EXPECT_EQ(a.connection.Count("ttd/inputs?"), recording) << "not on every frame";
    a.connection.Push("ttd.position", kId, PositionAt(2, "recording", 1000 + Session::kInputsEveryFrames));
    EXPECT_EQ(a.connection.Count("ttd/inputs?"), recording + 1);
}

TEST(TtdStudioInputs, TheTimelineDrawsARowPerDeviceAndPointsAtAHold)
{
    Attached a;
    TimelineView view(a.session);
    view.SetExpanded(true);  // the input block shows when the timeline is expanded
    view.SetBlockShown(TimelineView::Block::Input, true);
    view.SetBlockFolded(TimelineView::Block::Input, false);
    view.resize(1200, 400);
    QSignalSpy changed(&a.session, &Session::changed);
    ASSERT_TRUE(a.connection.Answer(
        "ttd/inputs?", 200,
        QJsonObject{{"spans", QJsonArray{Span("keyboard", "Q", 100, 300), Span("kempston", "fire", 600, -1)}}}));
    ASSERT_TRUE(changed.wait(1000));
    ASSERT_EQ(view.InputTrackRows().size(), 2);
    view.FitAll();

    // Q's row is the first under the block's title, fire's the second
    const QRectF block = view.BlockRect(TimelineView::Block::Input);
    ASSERT_FALSE(block.isEmpty());
    const double qY = block.top() + TimelineView::kBlockTitle + TimelineView::kInputRow / 2.0;
    const double fireY = qY + TimelineView::kInputRow;
    // Each clip's extent, found by pointing (the fit's scale is the view's business)
    auto extent = [&](double y, int hold) {
        int left = -1, right = -1;
        for (int x = 0; x < view.width(); ++x)
            if (view.InputHit(QPointF(x, y)) == hold)
            {
                left = left < 0 ? x : left;
                right = x;
            }
        return std::pair<int, int>{left, right};
    };
    const auto [qLeft, qRight] = extent(qY, 0);
    const auto [fireLeft, fireRight] = extent(fireY, 1);
    ASSERT_GT(qLeft, 0) << "Q's clip is there to point at";
    ASSERT_GT(fireLeft, qRight) << "fire is pressed after Q's release";
    EXPECT_EQ(extent(fireY, 0).first, -1) << "a row holds its own device's clips";
    // Q is held 200 frames, fire from 600 to the history's end 1000: twice as long (the pointing slack aside)
    const double ratio = static_cast<double>(fireRight - fireLeft) / std::max(1, qRight - qLeft);
    EXPECT_NEAR(ratio, 2.0, 0.15) << "a held button runs to the lineage's end";
    EXPECT_EQ(view.InputHoldText(0), "keyboard Q   100:7 .. 300:9   200 fr");
    EXPECT_EQ(view.InputHoldText(1), "kempston fire   600:7 .. (held)");
    view.SetExpanded(false);
    EXPECT_EQ(view.InputHit(QPointF(qLeft + 2, qY)), -1) << "collapsed: no blocks to point at";
}

TEST(TtdStudioInputs, AKeysHoldFindsWhenTheProgramReadIt)
{
    Attached a;
    Finder finder(a.session, a.connection);
    CauseChain why(a.session, a.connection);
    TimelineView view(a.session);
    view.SetFind(&finder, &why);
    QSignalSpy filled(&view, &TimelineView::findRequested);
    QSignalSpy changed(&a.session, &Session::changed);
    ASSERT_TRUE(a.connection.Answer(
        "ttd/inputs?", 200,
        QJsonObject{{"spans", QJsonArray{Span("keyboard", "SYMBOL", 100, 300), Span("kempston", "fire", 600, -1)}}}));
    ASSERT_TRUE(changed.wait(1000));
    ASSERT_EQ(a.session.InputSpans().size(), 2);

    EXPECT_FALSE(view.FindKeyRead(1)) << "find-event's key search reads the ZX keyboard only";
    ASSERT_TRUE(view.FindKeyRead(0));
    EXPECT_EQ(a.session.TargetFrame(), 100) << "pressed at 100:7: from that frame's start";
    ASSERT_EQ(filled.count(), 1);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.connection.Pending("ttd/find-event").isEmpty(); }, 1000));
    const QUrlQuery sent(QUrl(a.connection.calls[a.connection.Pending("ttd/find-event").first()].path).query());
    EXPECT_EQ(sent.queryItemValue("kind"), "key");
    EXPECT_EQ(sent.queryItemValue("key"), "SYMBOL");
    EXPECT_NE(sent.queryItemValue("pressed"), "false") << "pressed (the verb's default)";
    EXPECT_EQ(sent.queryItemValue("from_frame"), "100");
}

}  // namespace studio
