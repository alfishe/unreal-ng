// Watch tracks (README §7.4): the list read through G5 (on attach, again when the ttd.watches revision moves), the
// values from one memory-series call (changes_only, every watch's range, its pages followed), the value at a frame,
// the edits' calls, and a click on a change landing on the write (a seek to the frame before, Find exact from there).
#include "fakeconnection.h"
#include "model/causechain.h"
#include "model/finder.h"
#include "model/session.h"
#include "model/watches.h"
#include "widgets/findbar.h"
#include "widgets/timelineview.h"
#include "widgets/watchdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QAbstractItemModel>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTest>
#include <QUrlQuery>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionAt(qint64 frame, qint64 end = 1000, int branch = 0)
{
    return QJsonObject{{"frame", frame},  {"tinframe", 0},  {"first", 0},  {"end", end},
                       {"state", "detached"}, {"history", true}, {"paused", true}, {"fps", 50.0},
                       {"branch", QJsonObject{{"id", branch}}}};
}

QJsonObject Watch(const QString& name, const QString& range, int address, int size = 1, const QString& space = "cpu",
                  int page = -1)
{
    QJsonObject o{{"name", name}, {"space", space}, {"address", address}, {"size", size}, {"signed", false},
                  {"format", "dec"}, {"view", "values"}, {"range", range}};
    o.insert("page", page >= 0 ? QJsonValue(page) : QJsonValue());
    return o;
}

QJsonObject List(const QJsonArray& watches, int revision)
{
    return QJsonObject{{"watches", watches}, {"count", watches.size()}, {"max", 16}, {"revision", revision}};
}

QJsonObject Row(qint64 frame, const QJsonArray& data)
{
    return QJsonObject{{"frame", frame}, {"data", data}};
}

/// A row's data for one range (a braced QJsonArray{QJsonArray{...}} copies on some compilers instead of nesting)
QJsonArray OneRange(const QJsonArray& bytes)
{
    QJsonArray data;
    data.append(bytes);
    return data;
}

QJsonObject Series(const QJsonArray& rows, qint64 last, bool truncated = false, qint64 next = -1)
{
    QJsonObject o{{"rows", rows}, {"first_frame", 0}, {"last_frame", last}, {"truncated", truncated}};
    if (truncated)
        o.insert("next_from_frame", next);
    return o;
}

/// A session attached to kId with a history 0..1000, its start-up calls answered; the watch model built before the
/// attach (as the window builds it)
struct Attached
{
    test::FakeConnection connection;
    Session session{connection};
    Watches watches{session, connection};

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

    /// Answers the list with lives (cpu #5C3A, a byte) and score (ram7 #1800, a word)
    void TwoWatches(int revision = 1)
    {
        ASSERT_TRUE(connection.Answer("ttd/watches",
                                      200,
                                      List({Watch("lives", "cpu:0x5C3A:1", 0x5C3A),
                                            Watch("score", "ram7:0x1800:2", 0x1800, 2, "ram", 7)},
                                           revision)));
    }

    /// Answers every series call in flight with the same rows (a refresh asked meanwhile reads them again)
    void AnswerSeries(const QJsonObject& reply)
    {
        while (connection.Answer("ttd/memory-series", 200, reply))
        {
        }
    }

    QJsonObject PendingBody(const QString& path)
    {
        const QVector<int> pending = connection.Pending(path);
        return pending.isEmpty() ? QJsonObject() : connection.calls[pending.first()].body.toObject();
    }
};
}  // namespace

TEST(TtdStudioWatches, AWatchShowsItsValueInItsFormat)
{
    const QVector<WatchDef> list = ParseWatches(List({Watch("lives", "cpu:0x5C3A:1", 0x5C3A),
                                                      Watch("score", "ram7:0x1800:2", 0x1800, 2, "ram", 7)},
                                                     3));
    ASSERT_EQ(list.size(), 2);
    EXPECT_EQ(list[0].Where(), "#5C3A");
    EXPECT_EQ(list[0].page, -1);
    EXPECT_EQ(list[1].Where(), "ram7 #1800");
    EXPECT_EQ(list[1].range, "ram7:0x1800:2");

    WatchDef w = list[1];
    EXPECT_EQ(w.Value(0x34, 0x12), 0x1234);
    w.isSigned = true;
    EXPECT_EQ(w.Value(0xFF, 0xFF), -1);
    w.format = QStringLiteral("hex");
    EXPECT_EQ(w.Text(0x1F), "#001F");
    w.size = 1;
    w.format = QStringLiteral("bin");
    EXPECT_EQ(w.Text(0x1F), "%00011111");
    w.format = QStringLiteral("dec");
    EXPECT_EQ(w.Text(w.Value(0x80, 0)), "-128");

    // An edit sends only what differs; a rename as new_name
    WatchDef to = list[0];
    to.name = QStringLiteral("hearts");
    to.view = QStringLiteral("graph");
    const QJsonObject changes = WatchChanges(list[0], to);
    EXPECT_EQ(changes.size(), 2);
    EXPECT_EQ(changes.value("new_name").toString(), "hearts");
    EXPECT_EQ(changes.value("view").toString(), "graph");
}

TEST(TtdStudioWatches, TheListIsReadOnAttachAndWhenItsRevisionMoves)
{
    Attached a;
    ASSERT_EQ(a.connection.Pending("ttd/watches").size(), 1);
    EXPECT_TRUE(a.connection.subscribed.contains("ttd.watches"));
    a.TwoWatches(4);
    ASSERT_EQ(a.watches.List().size(), 2);
    EXPECT_EQ(a.watches.List()[1].name, "score");

    // The same revision: nothing asked; another one: the list again
    a.connection.Push("ttd.watches", kId, QJsonObject{{"available", true}, {"count", 2}, {"revision", 4}});
    EXPECT_TRUE(a.connection.Pending("ttd/watches").isEmpty());
    a.connection.Push("ttd.watches", kId, QJsonObject{{"available", true}, {"count", 1}, {"revision", 5}});
    ASSERT_EQ(a.connection.Pending("ttd/watches").size(), 1);
    ASSERT_TRUE(a.connection.Answer("ttd/watches", 200, List({Watch("score", "ram7:0x1800:2", 0x1800, 2, "ram", 7)}, 5)));
    ASSERT_EQ(a.watches.List().size(), 1);
    EXPECT_EQ(a.watches.List()[0].name, "score");
}

TEST(TtdStudioWatches, OneSeriesCallReadsEveryWatchAndTheChangesBecomeRuns)
{
    Attached a;
    a.TwoWatches();
    const QJsonObject body = a.PendingBody("ttd/memory-series");
    ASSERT_FALSE(body.isEmpty());
    EXPECT_EQ(body.value("ranges").toString(), "cpu:0x5C3A:1, ram7:0x1800:2");
    EXPECT_TRUE(body.value("changes_only").toBool());
    EXPECT_EQ(body.value("format").toString(), "values");
    EXPECT_FALSE(body.contains("from_frame"));

    // lives 3 -> 2 at F 10; score 256 -> 261 at F 25 (each row names every range's bytes)
    a.AnswerSeries(Series({Row(0, {QJsonArray{3}, QJsonArray{0, 1}}), Row(10, {QJsonArray{2}, QJsonArray{0, 1}}),
                           Row(25, {QJsonArray{2}, QJsonArray{5, 1}})},
                          1000));
    ASSERT_EQ(a.watches.Series().size(), 2);
    const WatchSeries& lives = a.watches.Series()[0];
    EXPECT_EQ(lives.frames, (QVector<qint64>{0, 10}));
    EXPECT_EQ(lives.values, (QVector<qint64>{3, 2}));
    const WatchSeries& score = a.watches.Series()[1];
    EXPECT_EQ(score.frames, (QVector<qint64>{0, 25}));
    EXPECT_EQ(score.values, (QVector<qint64>{256, 261}));
    EXPECT_EQ(score.min, 256);
    EXPECT_EQ(score.max, 261);
    EXPECT_EQ(a.watches.ReadTo(), 1000);

    // The value at a frame's start: the run holding it
    qint64 v = -1;
    ASSERT_TRUE(a.watches.ValueAt(0, 9, v));
    EXPECT_EQ(v, 3);
    ASSERT_TRUE(a.watches.ValueAt(0, 10, v));
    EXPECT_EQ(v, 2);
    ASSERT_TRUE(a.watches.ValueAt(1, 400, v));
    EXPECT_EQ(v, 261);
}

TEST(TtdStudioWatches, ATruncatedAnswerIsFollowedByItsNextPage)
{
    Attached a;
    a.TwoWatches();
    ASSERT_TRUE(a.connection.Answer("ttd/memory-series", 200,
                                    Series({Row(0, {QJsonArray{3}, QJsonArray{0, 0}}), Row(10, {QJsonArray{2}, QJsonArray{0, 0}})},
                                           1000, true, 11)));
    EXPECT_TRUE(a.watches.Busy());
    EXPECT_EQ(a.watches.ReadTo(), 10);
    const QJsonObject next = a.PendingBody("ttd/memory-series");
    ASSERT_FALSE(next.isEmpty());
    EXPECT_EQ(next.value("from_frame").toInteger(), 11);
    // The next page's first row repeats the values it starts with: no change there
    a.AnswerSeries(Series({Row(11, {QJsonArray{2}, QJsonArray{0, 0}}), Row(40, {QJsonArray{1}, QJsonArray{0, 0}})}, 1000));
    EXPECT_FALSE(a.watches.Busy());
    EXPECT_EQ(a.watches.Series()[0].frames, (QVector<qint64>{0, 10, 40}));
    EXPECT_EQ(a.watches.Series()[1].frames, (QVector<qint64>{0}));
    EXPECT_EQ(a.watches.ReadTo(), 1000);
    EXPECT_EQ(a.watches.Requests(), 2);
}

TEST(TtdStudioWatches, AnotherBranchReadsTheValuesAgainAChangeOfLookDoesNot)
{
    Attached a;
    a.TwoWatches();
    a.AnswerSeries(Series({Row(0, {QJsonArray{3}, QJsonArray{0, 0}})}, 1000));
    const int before = a.watches.Requests();

    // Only the format changed: the values stay
    QJsonObject hex = Watch("lives", "cpu:0x5C3A:1", 0x5C3A);
    hex["format"] = "hex";
    a.connection.Push("ttd.watches", kId, QJsonObject{{"revision", 2}});
    ASSERT_TRUE(a.connection.Answer("ttd/watches", 200,
                                    List({hex, Watch("score", "ram7:0x1800:2", 0x1800, 2, "ram", 7)}, 2)));
    EXPECT_EQ(a.watches.List()[0].format, "hex");
    EXPECT_EQ(a.watches.Requests(), before);
    EXPECT_EQ(a.watches.Series().size(), 2);

    // Another branch: asked again
    QSignalSpy changed(&a.session, &Session::changed);
    a.connection.Push("ttd.position", kId, PositionAt(400, 1000, 3));
    changed.wait(200);
    EXPECT_GT(a.watches.Requests(), before);
}

TEST(TtdStudioWatches, AnAnswerForTheOldRangesIsDroppedWhenTheListChanges)
{
    Attached a;
    a.TwoWatches();
    ASSERT_EQ(a.connection.Pending("ttd/memory-series").size(), 1);
    // The list loses lives while the walk for both is out: a walk for score alone starts at once
    a.connection.Push("ttd.watches", kId, QJsonObject{{"revision", 2}});
    ASSERT_TRUE(a.connection.Answer("ttd/watches", 200, List({Watch("score", "ram7:0x1800:2", 0x1800, 2, "ram", 7)}, 2)));
    ASSERT_EQ(a.connection.Pending("ttd/memory-series").size(), 2);
    ASSERT_TRUE(a.connection.Answer("ttd/memory-series", 200, Series({Row(0, {QJsonArray{3}, QJsonArray{0, 1}})}, 1000)));
    EXPECT_TRUE(a.watches.Series().isEmpty()) << "lives's byte is not score's value";
    ASSERT_EQ(a.PendingBody("ttd/memory-series").value("ranges").toString(), "ram7:0x1800:2");
    ASSERT_TRUE(a.connection.Answer("ttd/memory-series", 200, Series({Row(0, OneRange(QJsonArray{0, 1}))}, 1000)));
    ASSERT_EQ(a.watches.Series().size(), 1);
    EXPECT_EQ(a.watches.Series()[0].values, (QVector<qint64>{256}));
}

TEST(TtdStudioWatches, TheValuesAreReadOnlyWhileTheBlockIsOpen)
{
    // A8: a collapsed timeline (or the block hidden, folded) reads the list, never the values
    Attached a;
    TimelineView view(a.session);
    view.SetWatches(&a.watches);
    view.resize(1200, 600);
    view.SetBlockShown(TimelineView::Block::Watches, true);
    view.SetBlockFolded(TimelineView::Block::Watches, false);
    view.SetExpanded(false);
    a.TwoWatches();
    ASSERT_EQ(a.watches.List().size(), 2);
    EXPECT_FALSE(a.watches.Wanted());
    EXPECT_EQ(a.connection.Count("ttd/memory-series"), 0) << "collapsed";

    // Another branch meanwhile: still nothing; expanded: one walk for what was missed
    QSignalSpy changed(&a.session, &Session::changed);
    a.connection.Push("ttd.position", kId, PositionAt(400, 1000, 3));
    changed.wait(200);
    EXPECT_EQ(a.connection.Count("ttd/memory-series"), 0);
    view.SetExpanded(true);
    EXPECT_TRUE(a.watches.Wanted());
    ASSERT_EQ(a.connection.Pending("ttd/memory-series").size(), 1);
    a.AnswerSeries(Series({Row(0, {QJsonArray{3}, QJsonArray{0, 1}})}, 1000));
    EXPECT_EQ(a.watches.Series().size(), 2);

    // Folded: off again, the values kept; open with nothing new: no read
    view.SetBlockFolded(TimelineView::Block::Watches, true);
    EXPECT_FALSE(a.watches.Wanted());
    const int before = a.connection.Count("ttd/memory-series");
    view.SetBlockFolded(TimelineView::Block::Watches, false);
    EXPECT_EQ(a.connection.Count("ttd/memory-series"), before);
    EXPECT_EQ(a.watches.Series().size(), 2);
}

TEST(TtdStudioWatches, EditsGoThroughG5AndTheAnswerIsTheList)
{
    Attached a;
    a.TwoWatches();
    WatchDef w;
    w.name = QStringLiteral("level");
    w.address = 0x5C40;
    a.watches.Add(w, 0);
    QJsonObject body = a.PendingBody("ttd/watches");
    ASSERT_FALSE(body.isEmpty());
    EXPECT_EQ(a.connection.calls[a.connection.Pending("ttd/watches").first()].method, "POST");
    EXPECT_EQ(body.value("name").toString(), "level");
    EXPECT_EQ(body.value("address").toInt(), 0x5C40);
    EXPECT_EQ(body.value("position").toInt(), 0);
    EXPECT_FALSE(body.contains("page"));
    ASSERT_TRUE(a.connection.Answer("ttd/watches", 201,
                                    List({Watch("level", "cpu:0x5C40:1", 0x5C40), Watch("lives", "cpu:0x5C3A:1", 0x5C3A),
                                          Watch("score", "ram7:0x1800:2", 0x1800, 2, "ram", 7)},
                                         2)));
    EXPECT_EQ(a.watches.List().size(), 3);

    a.watches.Update(QStringLiteral("player x"), QJsonObject{{"view", "graph"}});
    EXPECT_EQ(a.connection.calls.last().method, "PATCH");
    EXPECT_TRUE(a.connection.calls.last().path.endsWith("ttd/watches/player%20x")) << a.connection.calls.last().path.toStdString();
    a.watches.Move(QStringLiteral("score"), 0);
    EXPECT_EQ(a.connection.calls.last().method, "POST");
    EXPECT_TRUE(a.connection.calls.last().path.endsWith("ttd/watches/score/move"));
    EXPECT_EQ(a.connection.calls.last().body.toObject().value("position").toInt(), 0);
    a.watches.Remove(QStringLiteral("lives"));
    EXPECT_EQ(a.connection.calls.last().method, "DELETE");

    // A refusal is said, the list stays
    ASSERT_TRUE(a.connection.Answer("ttd/watches/player", 409, QJsonObject{{"message", "a watch is named 'x'"}}));
    EXPECT_EQ(a.watches.Error(), "a watch is named 'x'");
    EXPECT_EQ(a.watches.List().size(), 3);
}

TEST(TtdStudioWatches, AClickOnAChangeLandsOnTheWrite)
{
    Attached a;
    Finder finder(a.session, a.connection);
    TimelineView view(a.session);
    view.SetFind(&finder, nullptr);
    view.SetWatches(&a.watches);
    view.resize(1200, 600);
    view.SetExpanded(true);
    view.SetBlockShown(TimelineView::Block::Watches, true);
    view.SetBlockFolded(TimelineView::Block::Watches, false);
    a.TwoWatches();
    a.AnswerSeries(Series({Row(0, {QJsonArray{3}, QJsonArray{0, 1}}), Row(10, {QJsonArray{2}, QJsonArray{0, 1}}),
                           Row(25, {QJsonArray{2}, QJsonArray{5, 1}})},
                          1000));
    view.FitAll();

    // The pointer on lives's change at F 10 (its edge at the frame's start)
    const QRectF block = view.BlockRect(TimelineView::Block::Watches);
    ASSERT_FALSE(block.isEmpty());
    const TimelineView::HorizontalScroll s = view.GetHorizontalScroll();
    const double perFrame = (view.width() - s.header) / s.visible;
    const double x = s.header + (10 - s.start) * perFrame;
    const double livesY = block.top() + TimelineView::kBlockTitle + 2 + TimelineView::kWatchRow / 2.0;
    EXPECT_EQ(view.WatchHit(QPointF(x, livesY)), (QPair<int, int>{0, 1}));
    EXPECT_EQ(view.WatchHit(QPointF(s.header / 2, livesY)), (QPair<int, int>{0, -1})) << "its name";
    EXPECT_EQ(view.WatchHit(QPointF(x, livesY + TimelineView::kWatchRow)).first, 1) << "score's row";

    // The write ran in F 9: the playhead goes to its start, then the first write that changed the byte from there
    const int seeks = a.connection.Count("ttd/seek");
    view.GoToWrite(0, 1);
    ASSERT_EQ(a.connection.Count("ttd/seek"), seeks + 1);
    const QJsonObject seek = a.connection.calls[a.connection.Pending("ttd/seek").last()].body.toObject();
    EXPECT_EQ(seek.value("frame").toInteger(), 9);
    EXPECT_EQ(seek.value("tinframe").toInteger(), 0);
    ASSERT_TRUE(finder.HasQuery());
    EXPECT_EQ(finder.Query().addr, "#5C3A");
    EXPECT_EQ(finder.Query().cond, "changed");
    EXPECT_TRUE(finder.Query().exact);
    EXPECT_FALSE(finder.Query().word);

    // A watch on a memory page: the frame the value is new in (Find searches CPU addresses)
    view.GoToWrite(1, 1);
    EXPECT_EQ(a.session.TargetFrame(), 25);
}

TEST(TtdStudioWatches, TheFormRefusesABadAddressAndATakenName)
{
    WatchDialog form(WatchDef(), {QStringLiteral("lives")}, true);
    EXPECT_FALSE(form.Problem().isEmpty()) << "no address yet";
    form.address->setText(QStringLiteral("$5C3A"));
    EXPECT_TRUE(form.Problem().isEmpty()) << form.Problem().toStdString();
    EXPECT_EQ(form.name->text(), "#5C3A") << "the default name: where it is";
    EXPECT_EQ(form.Result().address, 0x5C3A);
    form.address->setText(QStringLiteral("#FFFF"));
    form.size->setCurrentIndex(1);
    EXPECT_FALSE(form.Problem().isEmpty()) << "a word at #FFFF runs past the 64K";
    form.size->setCurrentIndex(0);
    form.name->setText(QStringLiteral("lives"));
    EXPECT_FALSE(form.Problem().isEmpty()) << "the name is taken";
    form.name->setText(QStringLiteral("score"));
    form.space->setCurrentIndex(form.space->findData(QStringLiteral("ram")));
    form.page->setValue(7);
    form.address->setText(QStringLiteral("0x1800"));
    const WatchDef w = form.Result();
    EXPECT_TRUE(form.Problem().isEmpty()) << form.Problem().toStdString();
    EXPECT_EQ(w.space, "ram");
    EXPECT_EQ(w.page, 7);
    EXPECT_EQ(w.address, 0x1800);
    EXPECT_EQ(w.name, "score");
}

TEST(TtdStudioWatches, TheAddressFieldTakesALabelAndTheNameDefaultsToIt)
{
    const QVector<WatchLabel> labels = ParseLabels(QJsonObject{
        {"labels", QJsonArray{QJsonObject{{"name", "SCORE"}, {"address", 0x8000}},
                              QJsonObject{{"name", "lives"}, {"address", 0x5C3A}},
                              QJsonObject{{"address", 1}}}}});  // no name: dropped
    ASSERT_EQ(labels.size(), 2);
    EXPECT_EQ(labels[0].name, "lives") << "by name, ignoring case";
    ASSERT_NE(FindLabel(labels, QStringLiteral("score")), nullptr) << "ignoring case";
    EXPECT_EQ(FindLabel(labels, QStringLiteral("score"))->address, 0x8000);
    EXPECT_EQ(FindLabel(labels, QStringLiteral("nope")), nullptr);
    ASSERT_NE(LabelAt(labels, 0x5C3A), nullptr);
    EXPECT_EQ(LabelAt(labels, 0x5C3A)->name, "lives");

    WatchDialog form(WatchDef(), {}, true);
    form.address->setText(QStringLiteral("lives"));
    EXPECT_FALSE(form.Problem().isEmpty()) << "no labels yet: a name is not an address";
    form.SetLabels(labels);
    EXPECT_TRUE(form.Problem().isEmpty()) << form.Problem().toStdString();
    EXPECT_EQ(form.Result().address, 0x5C3A);
    EXPECT_EQ(form.name->text(), "lives") << "the default name: the label";
    ASSERT_NE(form.address->completer(), nullptr);
    EXPECT_EQ(form.address->completer()->model()->rowCount(), 2);

    // A number at a label's address: the name is the label too; elsewhere where it is
    form.address->setText(QStringLiteral("#8000"));
    EXPECT_EQ(form.name->text(), "SCORE");
    form.address->setText(QStringLiteral("#8001"));
    EXPECT_EQ(form.name->text(), "#8001");

    // A label names a Z80 address: not an offset in a page
    form.address->setText(QStringLiteral("SCORE"));
    form.space->setCurrentIndex(form.space->findData(QStringLiteral("ram")));
    form.page->setValue(7);
    EXPECT_FALSE(form.Problem().isEmpty());
}

TEST(TtdStudioWatches, TheLabelsAreReadWhenAskedAndDroppedOnDetach)
{
    Attached a;
    QSignalSpy came(&a.watches, &Watches::labelsChanged);
    a.watches.ReadLabels();
    a.watches.ReadLabels();  // one in flight at a time
    EXPECT_EQ(a.connection.Pending("/labels").size(), 1);
    ASSERT_TRUE(a.connection.Answer("/labels", 200,
                                    QJsonObject{{"labels", QJsonArray{QJsonObject{{"name", "lives"}, {"address", 23610}}}}}));
    EXPECT_EQ(came.count(), 1);
    ASSERT_EQ(a.watches.Labels().size(), 1);
    EXPECT_EQ(a.watches.Labels()[0].address, 23610);

    // No symbols loaded: the list stays as it was, no signal
    a.watches.ReadLabels();
    ASSERT_TRUE(a.connection.Answer("/labels", 404, QJsonObject{}));
    EXPECT_EQ(came.count(), 1);
}

TEST(TtdStudioWatches, TheFindBarCompletesAndResolvesLabels)
{
    const QVector<WatchLabel> labels{{QStringLiteral("lives"), 0x5C3A}, {QStringLiteral("Draw"), 0x8000}};
    EXPECT_EQ(FindBar::ResolveAddress(QStringLiteral("LIVES"), labels), "#5C3A") << "ignoring case";
    EXPECT_EQ(FindBar::ResolveAddress(QStringLiteral("$5C3A"), labels), "$5C3A") << "a number as typed";
    EXPECT_EQ(FindBar::ResolveAddress(QStringLiteral("nothing"), labels), "nothing");
    WhyTarget target;
    ASSERT_TRUE(FindBar::ParseWhyTarget(QStringLiteral("Draw"), target, labels));
    EXPECT_TRUE(target.memory);
    EXPECT_EQ(target.addr, 0x8000);
    ASSERT_TRUE(FindBar::ParseWhyTarget(QStringLiteral("hl"), target, labels));
    EXPECT_FALSE(target.memory) << "a register before a label";
    EXPECT_FALSE(FindBar::ParseWhyTarget(QStringLiteral("nothing"), target, labels));

    // The bar reads the labels as it opens, its fields complete them and the query carries the address
    Attached a;
    Finder finder(a.session, a.connection);
    CauseChain why(a.session, a.connection);
    FindBar bar(finder, why);
    bar.SetLabelSource(&a.watches);
    bar.OpenFind();
    ASSERT_TRUE(a.connection.Answer(
        "/labels", 200,
        QJsonObject{{"labels", QJsonArray{QJsonObject{{"name", "lives"}, {"address", 0x5C3A}},
                                          QJsonObject{{"name", "Draw"}, {"address", 0x8000}}}}}));
    auto* address = bar.findChild<QLineEdit*>();
    ASSERT_NE(address, nullptr);
    ASSERT_NE(address->completer(), nullptr);
    EXPECT_EQ(address->completer()->model()->rowCount(), 2);
    FindQuery typed;
    typed.addr = QStringLiteral("lives");
    typed.cond = QStringLiteral("becomes");
    typed.value = QStringLiteral("0");
    bar.SetQuery(typed);
    EXPECT_EQ(bar.Query().addr, "#5C3A");
    bar.Run(Finder::Mode::Next);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.connection.Pending("ttd/find-event").isEmpty(); }, 1000));
    const QUrlQuery sent(QUrl(a.connection.calls[a.connection.Pending("ttd/find-event").first()].path).query());
    EXPECT_EQ(sent.queryItemValue("addr"), QString::number(0x5C3A));
}

TEST(TtdStudioWatches, WhyOnAWatchAsksTheChainOfItsByteAtThePlayhead)
{
    Attached a;
    Finder finder(a.session, a.connection);
    CauseChain why(a.session, a.connection);
    TimelineView view(a.session);
    view.SetWatches(&a.watches);
    view.SetFind(&finder, &why);
    a.TwoWatches();

    EXPECT_FALSE(view.AskWhyWatch(1)) << "score is a memory page's watch: the chain names CPU addresses";
    EXPECT_FALSE(view.AskWhyWatch(0, 1)) << "lives is one byte";
    ASSERT_TRUE(view.AskWhyWatch(0));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !a.connection.Pending("ttd/cause-chain").isEmpty(); }, 1000));
    const QUrlQuery sent(QUrl(a.connection.calls[a.connection.Pending("ttd/cause-chain").first()].path).query());
    EXPECT_EQ(sent.queryItemValue("addr"), QString::number(0x5C3A));
    EXPECT_FALSE(sent.hasQueryItem("phys_page")) << "the page mapped at the moment";
}

TEST(TtdStudioWatches, AMemoryLinkOfTheChainNamesItsAddress)
{
    WhyLink link;
    int address = 0;
    link.name = QStringLiteral("(#5C78 RAM 5)");
    ASSERT_TRUE(link.Address(address));
    EXPECT_EQ(address, 0x5C78);
    link.name = QStringLiteral("(#0038 ROM)");
    ASSERT_TRUE(link.Address(address));
    EXPECT_EQ(address, 0x38);
    link.name = QStringLiteral("A");
    EXPECT_FALSE(link.Address(address)) << "a register";
    link.name = QStringLiteral("HL");
    EXPECT_FALSE(link.Address(address));
}

TEST(TtdStudioWatches, DraggingANameToAnotherRowMovesTheWatch)
{
    Attached a;
    TimelineView view(a.session);
    view.SetWatches(&a.watches);
    view.resize(1200, 600);
    view.SetExpanded(true);
    // The Watches block alone (other tests leave other blocks shown in the settings)
    for (int b = 0; b < TimelineView::kBlockCount; ++b)
        view.SetBlockShown(static_cast<TimelineView::Block>(b), false);
    view.SetBlockShown(TimelineView::Block::Watches, true);
    view.SetBlockFolded(TimelineView::Block::Watches, false);
    a.TwoWatches();
    view.FitAll();
    QApplication::processEvents();
    const QRectF block = view.BlockRect(TimelineView::Block::Watches);
    ASSERT_FALSE(block.isEmpty());
    const int x = static_cast<int>(view.GetHorizontalScroll().header / 2);
    const int livesY = static_cast<int>(block.top() + TimelineView::kBlockTitle + 2 + TimelineView::kWatchRow / 2.0);
    const int scoreY = livesY + TimelineView::kWatchRow;

    ASSERT_EQ(view.WatchHit(QPointF(x, livesY)), (QPair<int, int>{0, -1})) << "lives's name";
    const auto send = [&view](QEvent::Type type, int px, int py, Qt::MouseButtons buttons) {
        QMouseEvent e(type, QPointF(px, py), view.mapToGlobal(QPointF(px, py)), Qt::LeftButton, buttons,
                      Qt::NoModifier);
        QApplication::sendEvent(&view, &e);
    };

    // A press and a release in place: no move (a click on a name)
    send(QEvent::MouseButtonPress, x, livesY, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, x, livesY, Qt::NoButton);
    EXPECT_TRUE(a.connection.Pending("/move").isEmpty());

    // lives onto score's row: lives goes to position 1
    send(QEvent::MouseButtonPress, x, livesY, Qt::LeftButton);
    EXPECT_EQ(view.WatchDropTarget(), 0) << "the press takes lives";
    send(QEvent::MouseMove, x, scoreY, Qt::LeftButton);
    EXPECT_EQ(view.WatchDropTarget(), 1);
    send(QEvent::MouseButtonRelease, x, scoreY, Qt::NoButton);
    EXPECT_EQ(view.WatchDropTarget(), -1);
    const QVector<int> moves = a.connection.Pending("ttd/watches/lives/move");
    ASSERT_EQ(moves.size(), 1);
    EXPECT_EQ(a.connection.calls[moves.first()].body.toObject().value("position").toInt(), 1);
}

}  // namespace studio
