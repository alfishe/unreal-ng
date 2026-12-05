// The input track: the recorded holds of the active lineage (GET /ttd/inputs, TTD Studio G1), one row per control that
// was used - a key, a joystick or pad button, a mouse button, a panel switch - each hold a clip from its press to its
// release (one still held runs to the lineage's end)
#pragma once

#include <QJsonValue>
#include <QString>
#include <QVector>

namespace studio
{

struct InputSpan
{
    QString device;        // keyboard, pc-keyboard, kempston, mouse, next-pad-left, connector-N, host-keys, panel
    QString control;       // the key or button: "Q", "SPACE", "fire", "left"
    qint64 from = 0;       // the press: frame and T-state
    qint64 fromT = 0;
    qint64 to = 0;         // the release (held: none yet)
    qint64 toT = 0;
    bool held = false;
};

/// A row of the track: one control and its holds, time-sorted
struct InputRow
{
    QString device;
    QString control;
    QString label;         // what the row's header says: the key for the ZX keyboard, else "device control"
    QVector<int> spans;    // indexes into the spans
    bool others = false;   // the last row of a full track: every control past the rows that fit
};

QVector<InputSpan> ParseInputSpans(const QJsonValue& body);

/// The rows: the ZX keyboard's keys first, then every other device's controls, each group in the order of first press.
/// More controls than maxRows: the last row holds the rest ("+N more")
QVector<InputRow> InputRows(const QVector<InputSpan>& spans, int maxRows);

/// The event kinds whose holds the track draws (the query's kinds: the mouse moves and the network stay out)
extern const char* const kHoldKinds;

}  // namespace studio
