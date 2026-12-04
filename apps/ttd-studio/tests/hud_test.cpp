#include "fakeconnection.h"
#include "../src/mainwindow.h"  // by path: unreal-qt has a mainwindow.h on this target's include path too
#include "net/connection.h"
#include "model/session.h"
#include "widgets/accessibility.h"
#include "widgets/hudoverlay.h"
#include "widgets/panels.h"
#include "widgets/timelineview.h"
#include "widgets/transportbar.h"

#include <QAccessible>
#include <QJsonArray>
#include <QJsonObject>
#include <QShortcut>
#include <QSignalSpy>

#include <algorithm>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

/// A session attached to kId with a history 0..1000 at frame 500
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
        connection.Push("ttd.position", kId,
                        QJsonObject{{"frame", 500}, {"tinframe", 0}, {"first", 0}, {"end", 1000}, {"state", "detached"},
                                    {"history", true}, {"paused", true}, {"fps", 50.0}});
    }
};

/// The child of an accessible interface with a name; nullptr when none has it
QAccessibleInterface* ChildNamed(QAccessibleInterface* parent, const QString& name)
{
    for (int i = 0; i < parent->childCount(); ++i)
        if (QAccessibleInterface* child = parent->child(i); child != nullptr && child->text(QAccessible::Name) == name)
            return child;
    return nullptr;
}

TEST(StudioHud, TheCardListsEveryKeyTheWindowBindsAndOpensAndCloses)
{
    StudioOptions options;
    options.url = QStringLiteral("ws://127.0.0.1:9/api/v1/ws");  // nothing listens: the window stays unattached
    options.guiControl = false;
    MainWindow window(options);
    HudOverlay& hud = window.Hud();

    QStringList listed;
    for (const KeyHint& hint : hud.Hints())
        listed += hint.keys.split(QStringLiteral(" / "));
    const QList<QShortcut*> shortcuts = window.findChildren<QShortcut*>();
    ASSERT_FALSE(shortcuts.isEmpty());
    for (const QShortcut* shortcut : shortcuts)
        EXPECT_TRUE(listed.contains(HudOverlay::KeyText(shortcut->key())))
            << qPrintable(HudOverlay::KeyText(shortcut->key())) << " is bound but not on the card";
    EXPECT_TRUE(std::any_of(hud.Hints().begin(), hud.Hints().end(),
                            [](const KeyHint& h) { return h.group == QLatin1String("Mouse"); }));

    EXPECT_FALSE(hud.isVisible());
    window.show();
    hud.Toggle();
    EXPECT_TRUE(hud.isVisible());
    EXPECT_EQ(hud.geometry(), hud.parentWidget()->rect());
    hud.Toggle();
    EXPECT_FALSE(hud.isVisible());
}

TEST(StudioAccessibility, TheTransportButtonsAreElementsAScreenReaderCanPress)
{
    InstallAccessibility();
    Attached a;
    TimelineView timeline(a.session, nullptr);
    TransportBar bar(a.session, timeline);
    bar.resize(1400, 64);
    bar.show();

    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(&bar);
    ASSERT_NE(iface, nullptr);
    // The readout, nine buttons, the speed bar
    ASSERT_EQ(iface->childCount(), 11);
    for (int i = 0; i < iface->childCount(); ++i)
    {
        EXPECT_FALSE(iface->child(i)->text(QAccessible::Name).isEmpty()) << i;
        EXPECT_FALSE(iface->child(i)->rect().isEmpty()) << i;
        EXPECT_EQ(iface->indexOfChild(iface->child(i)), i);
    }
    EXPECT_EQ(ChildNamed(iface, QStringLiteral("Position"))->text(QAccessible::Value),
              QStringLiteral("00:00:10.000, frame 500"));
    EXPECT_EQ(ChildNamed(iface, QStringLiteral("Step back one frame"))->text(QAccessible::Accelerator),
              QStringLiteral("←"));
    EXPECT_EQ(ChildNamed(iface, QStringLiteral("Shuttle speed"))->text(QAccessible::Value), QStringLiteral("stopped"));

    // A toggle: its state is the timeline's, its action flips it
    QAccessibleInterface* follow = ChildNamed(iface, QStringLiteral("Follow the playhead"));
    ASSERT_NE(follow, nullptr);
    const bool before = timeline.Follow();
    EXPECT_EQ(follow->state().checked, before);
    follow->actionInterface()->doAction(QAccessibleActionInterface::toggleAction());
    EXPECT_NE(timeline.Follow(), before);
    EXPECT_EQ(follow->state().checked, timeline.Follow());

    // A button: its press does what a click does (a step asks the emulator for a seek)
    const qsizetype calls = a.connection.calls.size();
    QAccessibleInterface* step = ChildNamed(iface, QStringLiteral("Step forward one frame"));
    ASSERT_NE(step, nullptr);
    EXPECT_EQ(step->actionInterface()->actionNames(), QStringList{QAccessibleActionInterface::pressAction()});
    step->actionInterface()->doAction(QAccessibleActionInterface::pressAction());
    EXPECT_GT(a.connection.calls.size(), calls);
}

TEST(StudioAccessibility, TheHeaderOffersTheCardAndTheThemes)
{
    InstallAccessibility();
    Attached a;
    StudioConnection unopened;  // never started: the header shows "not connected"
    HeaderStrip header(a.session, unopened);
    header.resize(1400, 40);
    header.show();
    (void)header.grab();  // paints once: the paint lays the buttons out

    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(&header);
    ASSERT_NE(iface, nullptr);
    ASSERT_EQ(iface->childCount(), 4);
    QSignalSpy help(&header, &HeaderStrip::helpRequested);
    QAccessibleInterface* card = ChildNamed(iface, QStringLiteral("Keyboard and mouse"));
    ASSERT_NE(card, nullptr);
    EXPECT_FALSE(card->rect().isEmpty());
    card->actionInterface()->doAction(QAccessibleActionInterface::pressAction());
    EXPECT_EQ(help.count(), 1);

    QSignalSpy themes(&header, &HeaderStrip::themeRequested);
    QAccessibleInterface* dark = ChildNamed(iface, QStringLiteral("Theme: dark"));
    ASSERT_NE(dark, nullptr);
    EXPECT_EQ(dark->role(), QAccessible::RadioButton);
    EXPECT_EQ(dark->state().checked, theme::CurrentMode() == theme::Mode::Dark);
    dark->actionInterface()->doAction(QAccessibleActionInterface::toggleAction());
    ASSERT_EQ(themes.count(), 1);
    EXPECT_EQ(themes[0][0].value<theme::Mode>(), theme::Mode::Dark);
}

TEST(StudioTimeline, TheDeleteQuestionSaysWhatGoesAndDeleteActsOnlyOnASelection)
{
    Attached a;
    auto row = [](int id, const char* name, QJsonValue parent, qint64 fork, qint64 end, bool active, bool pinned) {
        return QJsonObject{{"id", id}, {"name", name}, {"parent", parent},
                           {"fork", fork < 0 ? QJsonValue() : QJsonValue(QJsonObject{{"frame", fork}})},
                           {"end", QJsonObject{{"frame", end}}}, {"length", end - std::max<qint64>(0, fork)},
                           {"active", active}, {"on_lineage", active || id == 0}, {"pinned", pinned}};
    };
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 7}});
    ASSERT_TRUE(a.connection.Answer("ttd/branches?", 200,
                                    QJsonObject{{"branches", QJsonArray{row(0, "", QJsonValue(), -1, 1000, false, false),
                                                                        row(1, "try", 0, 400, 700, true, false),
                                                                        row(2, "deeper", 1, 600, 900, false, true)}}}));
    TimelineView view(a.session);

    const QString branch = view.DeleteQuestion(1);
    EXPECT_TRUE(branch.contains("\"try\" and the branch forked from it")) << branch.toStdString();
    EXPECT_TRUE(branch.contains("One of them is pinned")) << branch.toStdString();
    EXPECT_TRUE(branch.contains("goes back to \"main\" at frame 400")) << branch.toStdString();
    EXPECT_FALSE(view.DeleteQuestion(2).contains("goes back")) << "off the lineage: the machine stays";
    const QString trunk = view.DeleteQuestion(0);
    EXPECT_TRUE(trunk.contains("Delete \"main\": the whole history goes (3 branches")) << trunk.toStdString();
    EXPECT_TRUE(trunk.contains("Record starts a new recording")) << trunk.toStdString();
    EXPECT_TRUE(view.DeleteQuestion(42).isEmpty());

    // Nothing selected: Delete acts on the active branch; a selection wins; a deleted branch is no longer selected
    EXPECT_EQ(view.DeleteTarget(), 1);
    view.SelectBranch(2);
    EXPECT_EQ(view.SelectedBranch(), 2);
    EXPECT_EQ(view.DeleteTarget(), 2);
    QSignalSpy changed(&a.session, &Session::changed);
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 8}});
    a.connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{row(0, "", QJsonValue(), -1, 1000, true, false)}}});
    ASSERT_TRUE(changed.wait(1000));  // the change reaches the views on the UI tick
    EXPECT_EQ(view.SelectedBranch(), -1);
    EXPECT_EQ(view.DeleteTarget(), 0) << "the trunk alone: Delete clears the history";
}

}  // namespace
}  // namespace studio
