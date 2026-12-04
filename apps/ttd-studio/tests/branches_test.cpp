#include "model/branches.h"

#include <QJsonArray>
#include <QJsonObject>
#include <gtest/gtest.h>

#include <algorithm>

namespace studio
{
namespace
{
QJsonObject Row(int id, int parent, qint64 fork, qint64 end, bool active = false)
{
    QJsonObject o{{"id", id}, {"name", QStringLiteral("b%1").arg(id)}, {"end", QJsonObject{{"frame", end}}},
                  {"length", end - std::max<qint64>(0, fork)}, {"active", active}};
    o["parent"] = parent < 0 ? QJsonValue() : QJsonValue(parent);
    o["fork"] = fork < 0 ? QJsonValue() : QJsonValue(QJsonObject{{"frame", fork}, {"tinframe", 0}});
    return o;
}
}  // namespace

TEST(TtdStudioBranches, ParsesTheListOfTheBranchesVerb)
{
    QJsonObject first = Row(0, -1, -1, 900);
    first["tags"] = QJsonArray{"a", "b"};
    first["pinned"] = true;
    first["on_lineage"] = true;
    first["created_by"] = "user";
    const QVector<Branch> rows = ParseBranches(QJsonObject{{"branches", QJsonArray{first, Row(3, 0, 120, 400, true)}}});
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(rows[0].parent, -1);
    EXPECT_EQ(rows[0].forkFrame, -1);
    EXPECT_EQ(rows[0].endFrame, 900);
    EXPECT_EQ(rows[0].tags, (QStringList{"a", "b"}));
    EXPECT_TRUE(rows[0].pinned);
    EXPECT_TRUE(rows[0].onLineage);
    EXPECT_EQ(rows[0].createdBy, "user");
    EXPECT_EQ(rows[1].id, 3);
    EXPECT_EQ(rows[1].parent, 0);
    EXPECT_EQ(rows[1].forkFrame, 120);
    EXPECT_TRUE(rows[1].active);
}

TEST(TtdStudioBranches, LanesAreTheTreeDepthFirstChildrenByForkFrame)
{
    // trunk 0; 1 forks at 300, 2 at 100 (both from the trunk); 3 forks from 1 at 350
    const QVector<Branch> rows = ParseBranches(QJsonObject{
        {"branches", QJsonArray{Row(1, 0, 300, 800), Row(0, -1, -1, 1000), Row(3, 1, 350, 500), Row(2, 0, 100, 200)}}});
    const QVector<Lane> lanes = LayoutLanes(rows, 10);
    ASSERT_EQ(lanes.size(), 4);
    QVector<int> order;
    for (const Lane& lane : lanes)
        order.append(rows[lane.branch].id);
    EXPECT_EQ(order, (QVector<int>{0, 2, 1, 3}));
    EXPECT_EQ(lanes[0].depth, 0);
    EXPECT_EQ(lanes[0].start, 10);  // the trunk starts with the history
    EXPECT_EQ(lanes[0].parentLane, -1);
    EXPECT_EQ(lanes[1].depth, 1);
    EXPECT_EQ(lanes[1].start, 100);
    EXPECT_EQ(lanes[1].parentLane, 0);
    EXPECT_EQ(lanes[3].depth, 2);
    EXPECT_EQ(lanes[3].parentLane, 2);
    EXPECT_EQ(lanes[3].end, 500);
}

TEST(TtdStudioBranches, ACycleOrAMissingParentStillGivesEveryBranchOneLane)
{
    const QVector<Branch> rows =
        ParseBranches(QJsonObject{{"branches", QJsonArray{Row(5, 6, 10, 20), Row(6, 5, 12, 30), Row(7, 99, 15, 40)}}});
    const QVector<Lane> lanes = LayoutLanes(rows, 0);
    ASSERT_EQ(lanes.size(), 3);
    QVector<int> seen;
    for (const Lane& lane : lanes)
        seen.append(rows[lane.branch].id);
    std::sort(seen.begin(), seen.end());
    EXPECT_EQ(seen, (QVector<int>{5, 6, 7}));
}

TEST(TtdStudioBranches, TheRootReadsMainWhateverTheEmulatorCallsIt)
{
    EXPECT_EQ(DisplayName(QString()), "main");
    EXPECT_EQ(DisplayName(QStringLiteral("trunk")), "main") << "the emulator's name for the root";
    EXPECT_EQ(DisplayName(QStringLiteral("try")), "try");
}

TEST(TtdStudioBranches, AColorIsAPaletteIndexOrTheDefault)
{
    const QVector<Branch> rows = ParseBranches(QJsonObject{
        {"branches", QJsonArray{QJsonObject{{"id", 0}, {"color", QJsonValue()}},
                                QJsonObject{{"id", 1}, {"parent", 0}, {"color", 13}}}}});
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(rows[0].color, -1);
    EXPECT_EQ(rows[1].color, 13);
}

}  // namespace studio
