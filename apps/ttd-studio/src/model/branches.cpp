#include "model/branches.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <functional>

namespace studio
{

QString DisplayName(const QString& name)
{
    return name.isEmpty() || name == QLatin1String("trunk") ? QStringLiteral("main") : name;
}

QVector<Branch> ParseBranches(const QJsonValue& body)
{
    QVector<Branch> rows;
    const QJsonArray list = body.toObject().value("branches").toArray();
    rows.reserve(list.size());
    for (const QJsonValue& item : list)
    {
        const QJsonObject o = item.toObject();
        Branch b;
        b.id = o.value("id").toInt();
        b.guid = o.value("guid").toString();
        b.name = o.value("name").toString();
        b.parent = o.value("parent").isDouble() ? o.value("parent").toInt() : -1;
        const QJsonValue fork = o.value("fork");
        b.forkFrame = fork.isObject() ? fork.toObject().value("frame").toInteger(-1) : -1;
        b.endFrame = o.value("end").toObject().value("frame").toInteger();
        b.length = o.value("length").toInteger();
        b.createdBy = o.value("created_by").toString();
        b.reason = o.value("reason").toString();
        b.note = o.value("note").toString();
        for (const QJsonValue& tag : o.value("tags").toArray())
            b.tags.append(tag.toString());
        b.pinned = o.value("pinned").toBool();
        b.active = o.value("active").toBool();
        b.onLineage = o.value("on_lineage").toBool();
        b.color = o.value("color").isDouble() ? o.value("color").toInt(-1) : -1;
        b.children = o.value("children").toInt();
        rows.append(b);
    }
    return rows;
}

QVector<Lane> LayoutLanes(const QVector<Branch>& branches, qint64 firstFrame)
{
    QHash<int, int> indexById;
    for (int i = 0; i < branches.size(); ++i)
        indexById.insert(branches[i].id, i);

    // Children per parent index (-1: roots), by fork frame, then id
    QHash<int, QVector<int>> children;
    for (int i = 0; i < branches.size(); ++i)
    {
        const Branch& b = branches[i];
        const int parent = (b.parent >= 0 && indexById.contains(b.parent) && b.parent != b.id)
                               ? indexById.value(b.parent)
                               : -1;
        children[parent].append(i);
    }
    for (auto it = children.begin(); it != children.end(); ++it)
        std::sort(it->begin(), it->end(), [&](int a, int b) {
            const Branch& x = branches[a];
            const Branch& y = branches[b];
            if (x.forkFrame != y.forkFrame)
                return x.forkFrame < y.forkFrame;
            return x.id < y.id;
        });

    QVector<Lane> lanes;
    lanes.reserve(branches.size());
    QVector<bool> placed(branches.size(), false);
    std::function<void(int, int, int, bool)> visit = [&](int index, int depth, int parentLane, bool last) {
        if (placed[index])
            return;  // a cycle in malformed data: each row once
        placed[index] = true;
        const Branch& b = branches[index];
        Lane lane;
        lane.branch = index;
        lane.depth = depth;
        lane.parentLane = parentLane;
        lane.start = b.forkFrame >= 0 ? b.forkFrame : firstFrame;
        lane.end = std::max(lane.start, b.endFrame);
        lane.lastChild = last;
        const int self = static_cast<int>(lanes.size());
        lanes.append(lane);
        const QVector<int> kids = children.value(index);
        for (int k = 0; k < kids.size(); ++k)
            visit(kids[k], depth + 1, self, k + 1 == kids.size());
    };
    const QVector<int> roots = children.value(-1);
    for (int r = 0; r < roots.size(); ++r)
        visit(roots[r], 0, -1, r + 1 == roots.size());
    for (int i = 0; i < branches.size(); ++i)  // rows only reachable through a cycle
        if (!placed[i])
            visit(i, 0, -1, true);
    return lanes;
}

}  // namespace studio
