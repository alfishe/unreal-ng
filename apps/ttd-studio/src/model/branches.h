// The branch table as the studio shows it: rows of GET /ttd/branches and their lanes, a tree in depth-first order
// (the trunk first, a branch right under the branch it forked from, siblings by fork frame).
#pragma once

#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

namespace studio
{

struct Branch
{
    int id = 0;
    QString guid;
    QString name;
    int parent = -1;          // -1: the trunk
    qint64 forkFrame = -1;    // -1: the trunk (it starts at the history's first frame)
    qint64 endFrame = 0;
    qint64 length = 0;        // frames
    QString createdBy;
    QString reason;
    QString note;
    QStringList tags;
    bool pinned = false;
    int color = -1;           // the tag palette's index, -1: the default (main one color, the forks another)
    bool active = false;      // the machine's line
    bool onLineage = false;   // the active branch or one of its ancestors
    int children = 0;
};

struct Lane
{
    int branch = 0;        // index into the rows
    int depth = 0;         // 0 for the trunk
    int parentLane = -1;   // the lane of the branch it forked from
    qint64 start = 0;      // first frame drawn (the fork frame; the trunk's first frame)
    qint64 end = 0;
    bool lastChild = true; // no later sibling below it (tree connectors)
};

/// What the studio calls a branch: the root's empty name and the emulator's "trunk" read "main" (owner, 2026-12-04)
QString DisplayName(const QString& name);

/// The rows of a GET /ttd/branches answer (missing or malformed fields keep their defaults)
QVector<Branch> ParseBranches(const QJsonValue& body);

/// One lane per branch in tree order; the trunk starts at firstFrame
QVector<Lane> LayoutLanes(const QVector<Branch>& branches, qint64 firstFrame);

}  // namespace studio
