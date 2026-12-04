// Marks: the TTD bookmarks as the studio shows them, one on a branch at a moment, with a name, tags and a color from
// the fixed tag palette (GET /ttd/bookmarks; the ttd.bookmarks topic's revision says when to read them again)
#pragma once

#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

namespace studio
{

struct Mark
{
    QString label;         // the bookmark's label: its key, unique in the session
    qint64 frame = 0;
    qint64 tinframe = 0;
    int branch = 0;        // the branch holding the moment (0 the trunk)
    int color = -1;        // the tag palette's index, -1 none
    QStringList tags;
    QString note;
};

QVector<Mark> ParseMarks(const QJsonValue& body);

/// "Mark N": the lowest N no mark carries yet
QString NextMarkLabel(const QVector<Mark>& marks);

}  // namespace studio
