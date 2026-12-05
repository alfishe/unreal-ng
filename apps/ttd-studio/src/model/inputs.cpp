#include "model/inputs.h"

#include <QJsonArray>
#include <QJsonObject>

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
            if (rows[r].device == s.device && rows[r].control == s.control)
                return r;
        InputRow row;
        row.device = s.device;
        row.control = s.control;
        row.label = s.device == QLatin1String("keyboard") ? s.control : s.device + QLatin1Char(' ') + s.control;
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

}  // namespace studio
