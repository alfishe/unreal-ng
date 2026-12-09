// Barriers: the moments a replay cannot cross (GET /ttd/markers): something outside the recorded inputs changed the
// machine there - the tape started or stopped, a disk was written, a debugger edited memory or registers, a reset. A
// seek stops at one; the ruler draws each as a diamond in its kind's color (README §3, §5). They belong to the active
// lineage: read again when it changes and as a recording grows, like the input track
#pragma once

#include <QJsonValue>
#include <QString>
#include <QVector>

namespace studio
{

struct Barrier
{
    qint64 frame = 0;
    qint64 tinframe = 0;
    QString kind;    // tape_control, disk_write, debugger_edit, hardware_reset, other
    QString reason;  // the emulator's words ("tape play", "write track 12")
};

/// The markers of a GET /ttd/markers answer, time-sorted
QVector<Barrier> ParseBarriers(const QJsonValue& body);

/// What a person reads for a kind ("Tape control"); an unknown kind as it came
QString BarrierKindName(const QString& kind);

/// The first barrier after (forward) or before the moment (index into the list), -1 none
int NextBarrier(const QVector<Barrier>& barriers, qint64 frame, qint64 tinframe, bool forward);

}  // namespace studio
