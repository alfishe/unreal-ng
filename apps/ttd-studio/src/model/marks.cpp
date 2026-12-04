#include "model/marks.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

namespace studio
{

QVector<Mark> ParseMarks(const QJsonValue& body)
{
    QVector<Mark> marks;
    for (const QJsonValue& item : body.toObject().value("bookmarks").toArray())
    {
        const QJsonObject o = item.toObject();
        Mark m;
        m.label = o.value("label").toString();
        m.frame = o.value("frame").toInteger();
        m.tinframe = o.value("tinframe").toInteger();
        m.branch = o.value("branch").toInt(0);
        m.color = o.value("color").isDouble() ? o.value("color").toInt() : -1;
        for (const QJsonValue& tag : o.value("tags").toArray())
            m.tags.append(tag.toString());
        m.note = o.value("note").toString();
        if (!m.label.isEmpty())
            marks.append(m);
    }
    return marks;
}

QString NextMarkLabel(const QVector<Mark>& marks)
{
    QSet<QString> taken;
    for (const Mark& m : marks)
        taken.insert(m.label);
    for (int n = 1;; ++n)
    {
        const QString label = QStringLiteral("Mark %1").arg(n);
        if (!taken.contains(label))
            return label;
    }
}

}  // namespace studio
