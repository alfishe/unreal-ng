// The timeline's horizontal scroll bar: shown only while the history is wider than the view, its thumb tells how
// much and where, a drag or a press on the track moves the view, the wheel pans.
#include "fakeconnection.h"
#include "model/session.h"
#include "widgets/timelineview.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

/// A session attached to kId with a history 0..10000, its start-up calls answered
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
        connection.Push("ttd.position", kId,
                        QJsonObject{{"frame", 500}, {"tinframe", 0}, {"first", 0}, {"end", 10000}, {"state", "detached"},
                                    {"history", true}, {"paused", true}, {"fps", 50.0}});
        changed.wait(200);
    }
};

void Press(QWidget& w, QEvent::Type type, double x, Qt::MouseButtons buttons)
{
    const QPointF at(x, w.height() / 2.0);
    QMouseEvent event(type, at, w.mapToGlobal(at), Qt::LeftButton, buttons, Qt::NoModifier);
    QApplication::sendEvent(&w, &event);
}
}  // namespace

TEST(TtdStudioTimelineScroll, ShownOnlyWhenTheHistoryIsWiderAndADragMovesTheView)
{
    Attached a;
    QWidget box;
    auto* column = new QVBoxLayout(&box);
    column->setContentsMargins(0, 0, 0, 0);
    auto* view = new TimelineView(a.session);
    auto* bar = new TimelineScrollBar(*view);
    column->addWidget(view, 1);
    column->addWidget(bar);
    box.resize(1000, 300);
    box.show();
    view->FitAll();
    ASSERT_TRUE(QTest::qWaitFor([&] { return !view->GetHorizontalScroll().Needed(); }, 1000));
    bar->Sync();
    EXPECT_FALSE(bar->isVisible()) << "the whole history in view: no bar";

    // Zoomed in: the bar shows, its thumb as wide as the share of the history in view
    view->ZoomBy(8);
    bar->Sync();
    ASSERT_TRUE(bar->isVisible());
    QTest::qWait(1);
    const TimelineView::HorizontalScroll s = view->GetHorizontalScroll();
    ASSERT_TRUE(s.Needed());
    const QRectF thumb = bar->Thumb();
    ASSERT_FALSE(thumb.isEmpty());
    const double track = bar->width() - s.header - 4;
    EXPECT_NEAR(thumb.width() / track, s.visible / (s.hi - s.lo + s.visible), 0.02);

    // The thumb dragged to the right end: the view at the history's end
    Press(*bar, QEvent::MouseButtonPress, thumb.center().x(), Qt::LeftButton);
    Press(*bar, QEvent::MouseMove, bar->width() + 500, Qt::LeftButton);
    Press(*bar, QEvent::MouseButtonRelease, bar->width() + 500, Qt::NoButton);
    EXPECT_DOUBLE_EQ(view->GetHorizontalScroll().start, view->GetHorizontalScroll().hi);
    // A press on the track's left end: the view back at the start
    Press(*bar, QEvent::MouseButtonPress, s.header + 3, Qt::LeftButton);
    Press(*bar, QEvent::MouseButtonRelease, s.header + 3, Qt::NoButton);
    EXPECT_DOUBLE_EQ(view->GetHorizontalScroll().start, view->GetHorizontalScroll().lo);

    // A plain vertical mouse wheel over the bar pans
    const double before = view->GetHorizontalScroll().start;
    const QPointF at(bar->width() / 2.0, bar->height() / 2.0);
    QWheelEvent wheel(at, bar->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                      false);
    QApplication::sendEvent(bar, &wheel);
    EXPECT_GT(view->GetHorizontalScroll().start, before);
}

}  // namespace studio
