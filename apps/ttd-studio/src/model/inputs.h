// The input track: the recorded holds of the active lineage (GET /ttd/inputs, TTD Studio G1), one row per device that
// was used - the keyboard, a joystick or pad, the mouse, a panel - each hold a clip from its press to its release (one
// still held runs to the lineage's end); overlapping holds on a row draw as one clip naming its controls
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

/// A row of the track: one device and the holds of its controls, time-sorted
struct InputRow
{
    QString device;
    QString label;         // what the row's header says: the device
    QVector<int> spans;    // indexes into the spans
    bool others = false;   // the last row of a full track: every control past the rows that fit
};

QVector<InputSpan> ParseInputSpans(const QJsonValue& body);

/// The rows: the ZX keyboard first, then every other device in the order of first press. More devices than maxRows: the
/// last row holds the rest ("+N more")
QVector<InputRow> InputRows(const QVector<InputSpan>& spans, int maxRows);

/// The clips of a row: runs of overlapping holds (a hold still down runs to `end`), each with its spans
struct InputRun
{
    qint64 from = 0;
    qint64 to = 0;
    QVector<int> spans;
};
QVector<InputRun> InputRuns(const QVector<InputSpan>& spans, const InputRow& row, qint64 end);
/// The run's controls in the order of press, each once ("L O A D")
QString InputRunLabel(const QVector<InputSpan>& spans, const InputRun& run, bool withDevice);

/// The event kinds whose holds the track draws (the query's kinds: the mouse moves and the network stay out)
extern const char* const kHoldKinds;

}  // namespace studio
