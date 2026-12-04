#include "widgets/tageditor.h"

#include <QLineEdit>
#include <QSignalSpy>
#include <QTest>

#include <gtest/gtest.h>

namespace studio
{
namespace
{

TEST(TtdStudioTags, OnlyTheCoresTagsAreValid)
{
    EXPECT_TRUE(TagChips::Valid(QStringLiteral("boss_2.v-1")));
    EXPECT_FALSE(TagChips::Valid(QString()));
    EXPECT_FALSE(TagChips::Valid(QStringLiteral("a b")));
    EXPECT_FALSE(TagChips::Valid(QStringLiteral("a,b")));
    EXPECT_FALSE(TagChips::Valid(QStringLiteral("босс")));
    EXPECT_FALSE(TagChips::Valid(QString(TagChips::kMaxLength + 1, QLatin1Char('x'))));
}

TEST(TtdStudioTags, TypedWordsBecomeChipsAndBackspaceDropsTheLast)
{
    TagEditor editor({QStringLiteral("boss")});
    editor.resize(300, editor.heightForWidth(300));
    QSignalSpy changed(&editor, &TagEditor::changed);
    QTest::keyClicks(editor.Input(), QStringLiteral("bug,door level"));
    EXPECT_EQ(editor.Tags(), (QStringList{"boss", "bug", "door"})) << "comma and space add";
    EXPECT_EQ(editor.Input()->text(), QStringLiteral("level")) << "not added until a separator or Enter";
    QTest::keyClick(editor.Input(), Qt::Key_Return);
    EXPECT_EQ(editor.Tags().last(), QStringLiteral("level"));
    QTest::keyClicks(editor.Input(), QStringLiteral("bug "));
    EXPECT_EQ(editor.Tags().size(), 4) << "a tag already there is not added twice";
    QTest::keyClicks(editor.Input(), QStringLiteral("x!y"));
    EXPECT_EQ(editor.Input()->text(), QStringLiteral("xy")) << "a character the core refuses is not typed";
    editor.Input()->clear();
    QTest::keyClick(editor.Input(), Qt::Key_Backspace);
    EXPECT_EQ(editor.Tags(), (QStringList{"boss", "bug", "door"}));
    editor.Remove(0);
    EXPECT_EQ(editor.Tags(), (QStringList{"bug", "door"}));
    EXPECT_EQ(changed.count(), 5);
}

TEST(TtdStudioTags, EnterOnAnEmptyInputAcceptsAndEscapeCancels)
{
    TagEditor editor({}, 2);
    QSignalSpy accepted(&editor, &TagEditor::accepted);
    QSignalSpy canceled(&editor, &TagEditor::canceled);
    QTest::keyClicks(editor.Input(), QStringLiteral("a b c "));
    EXPECT_EQ(editor.Tags(), (QStringList{"a", "b"})) << "at most maxTags";
    QTest::keyClick(editor.Input(), Qt::Key_Return);
    EXPECT_EQ(accepted.count(), 1);
    QTest::keyClick(editor.Input(), Qt::Key_Escape);
    EXPECT_EQ(canceled.count(), 1);
}

TEST(TtdStudioTags, ThePopupAppliesChangesAndEscapeDropsThem)
{
    QStringList applied;
    int calls = 0;
    TagPopup* popup = TagPopup::Open(nullptr, QPoint(100, 100), QStringLiteral("Tags"), {QStringLiteral("a")}, 0,
                                     [&](const QStringList& tags) {
                                         applied = tags;
                                         ++calls;
                                     });
    QTest::keyClicks(popup->Editor()->Input(), QStringLiteral("b"));
    popup->close();  // a click outside: what was typed counts
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(applied, (QStringList{"a", "b"}));

    popup = TagPopup::Open(nullptr, QPoint(100, 100), QStringLiteral("Tags"), {QStringLiteral("a")}, 0,
                           [&](const QStringList&) { ++calls; });
    QTest::keyClicks(popup->Editor()->Input(), QStringLiteral("b "));
    QTest::keyClick(popup->Editor()->Input(), Qt::Key_Escape);
    EXPECT_EQ(calls, 1) << "Escape applies nothing";

    popup = TagPopup::Open(nullptr, QPoint(100, 100), QStringLiteral("Tags"), {QStringLiteral("a")}, 0,
                           [&](const QStringList&) { ++calls; });
    popup->close();
    EXPECT_EQ(calls, 1) << "closed unchanged: nothing to apply";
}

}  // namespace
}  // namespace studio
