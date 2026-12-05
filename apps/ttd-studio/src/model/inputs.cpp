#include "model/inputs.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>

namespace studio
{

const char* const kHoldKinds =
    "key,keyboard-reset,pc-key,joystick,mouse-buttons,next-pad,connector-state,host-keys,front-panel-switch";

QVector<InputSpan> ParseInputSpans(const QJsonValue& body)
{
    QVector<InputSpan> spans;
    for (const QJsonValue& item : body.toObject().value("spans").toArray())
    {
        const QJsonObject o = item.toObject();
        InputSpan s;
        s.device = o.value("device").toString();
        s.control = o.value("control").toString();
        const QJsonObject from = o.value("from").toObject();
        s.from = from.value("frame").toInteger();
        s.fromT = from.value("tinframe").toInteger();
        s.held = o.value("held").toBool();
        if (!s.held)
        {
            const QJsonObject to = o.value("to").toObject();
            s.to = to.value("frame").toInteger();
            s.toT = to.value("tinframe").toInteger();
        }
        if (!s.device.isEmpty() && !s.control.isEmpty())
            spans.append(s);
    }
    std::stable_sort(spans.begin(), spans.end(), [](const InputSpan& a, const InputSpan& b) {
        return a.from != b.from ? a.from < b.from : a.fromT < b.fromT;
    });
    return spans;
}

QVector<InputRow> InputRows(const QVector<InputSpan>& spans, int maxRows)
{
    QVector<InputRow> rows;
    auto rowOf = [&](const InputSpan& s) {
        for (int r = 0; r < rows.size(); ++r)
            if (rows[r].device == s.device)
                return r;
        InputRow row;
        row.device = s.device;
        row.label = s.device;
        rows.append(row);
        return static_cast<int>(rows.size()) - 1;
    };
    for (int i = 0; i < spans.size(); ++i)
        rows[rowOf(spans[i])].spans.append(i);
    // The ZX keyboard first, each group keeping the order of first press
    std::stable_partition(rows.begin(), rows.end(),
                          [](const InputRow& r) { return r.device == QLatin1String("keyboard"); });
    if (maxRows > 0 && rows.size() > maxRows)
    {
        InputRow rest;
        rest.others = true;
        rest.label = QStringLiteral("+%1 more").arg(rows.size() - maxRows + 1);
        for (int r = maxRows - 1; r < rows.size(); ++r)
            rest.spans += rows[r].spans;
        std::sort(rest.spans.begin(), rest.spans.end());   // the spans are time-sorted: their indexes too
        rows.resize(maxRows - 1);
        rows.append(rest);
    }
    return rows;
}

QVector<InputRun> InputRuns(const QVector<InputSpan>& spans, const InputRow& row, qint64 end)
{
    QVector<InputRun> runs;
    for (int index : row.spans)  // time-sorted by press
    {
        const InputSpan& s = spans[index];
        const qint64 to = s.held ? std::max(end, s.from + 1) : std::max(s.to, s.from);
        if (!runs.isEmpty() && s.from <= runs.last().to)
        {
            runs.last().to = std::max(runs.last().to, to);
            runs.last().spans.append(index);
        }
        else
            runs.append({s.from, to, {index}});
    }
    return runs;
}

QString InputRunLabel(const QVector<InputSpan>& spans, const InputRun& run, bool withDevice)
{
    QStringList names;
    for (int index : run.spans)
    {
        const InputSpan& s = spans[index];
        const QString name = withDevice ? s.device + QLatin1Char(' ') + s.control : s.control;
        if (!names.contains(name))
            names.append(name);
    }
    return names.join(QLatin1Char(' '));
}

}  // namespace studio
