#include "model/barriers.h"

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>

namespace studio
{

QVector<Barrier> ParseBarriers(const QJsonValue& body)
{
    QVector<Barrier> out;
    for (const QJsonValue& item : body.toObject().value("markers").toArray())
    {
        const QJsonObject o = item.toObject();
        if (!o.value("frame").isDouble())
            continue;
        Barrier b;
        b.frame = o.value("frame").toInteger();
        b.tinframe = o.value("tinframe").toInteger();
        b.kind = o.value("kind").toString();
        b.reason = o.value("reason").toString();
        out.append(b);
    }
    std::stable_sort(out.begin(), out.end(), [](const Barrier& a, const Barrier& b) {
        return a.frame != b.frame ? a.frame < b.frame : a.tinframe < b.tinframe;
    });
    return out;
}

QString BarrierKindName(const QString& kind)
{
    if (kind == QLatin1String("tape_control"))
        return QStringLiteral("Tape control");
    if (kind == QLatin1String("disk_write"))
        return QStringLiteral("Disk write");
    if (kind == QLatin1String("debugger_edit"))
        return QStringLiteral("Debugger edit");
    if (kind == QLatin1String("hardware_reset"))
        return QStringLiteral("Reset");
    if (kind == QLatin1String("other"))
        return QStringLiteral("Other");
    return kind;
}

int NextBarrier(const QVector<Barrier>& barriers, qint64 frame, qint64 tinframe, bool forward)
{
    const auto before = [&](const Barrier& b) { return b.frame != frame ? b.frame < frame : b.tinframe < tinframe; };
    const auto after = [&](const Barrier& b) { return b.frame != frame ? b.frame > frame : b.tinframe > tinframe; };
    if (forward)
    {
        for (int i = 0; i < barriers.size(); ++i)
            if (after(barriers[i]))
                return i;
        return -1;
    }
    for (int i = static_cast<int>(barriers.size()) - 1; i >= 0; --i)
        if (before(barriers[i]))
            return i;
    return -1;
}

}  // namespace studio
