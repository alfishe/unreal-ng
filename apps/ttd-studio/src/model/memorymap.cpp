#include "model/memorymap.h"

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>

#include "model/session.h"
#include "net/connection.h"

namespace studio
{

MemoryGrid ParseActivity(const QJsonValue& body)
{
    MemoryGrid g;
    const QJsonObject o = body.toObject();
    g.space = o.value(QStringLiteral("space")).toString();
    g.from = o.value(QStringLiteral("from_frame")).toInteger(-1);
    g.to = o.value(QStringLiteral("to_frame")).toInteger(-1);
    g.bucket = std::max<qint64>(1, o.value(QStringLiteral("bucket_size")).toInteger(1));
    g.columns = o.value(QStringLiteral("columns")).toInt();
    g.covered = o.value(QStringLiteral("covered")).toBool();
    g.coveredFrom = o.value(QStringLiteral("covered_from")).toInteger(-1);
    g.coveredTo = o.value(QStringLiteral("covered_to")).toInteger(-1);
    g.unmapped = o.value(QStringLiteral("unmapped_frames")).toInteger();
    for (const QJsonValue& v : o.value(QStringLiteral("rows")).toArray())
    {
        const QJsonObject r = v.toObject();
        MemoryGrid::Row row;
        const QJsonValue page = r.value(QStringLiteral("page"));
        row.page = page.isString() ? MemoryGrid::kRomPage : (page.isDouble() ? page.toInt() : -1);
        row.from = static_cast<quint32>(r.value(QStringLiteral("from")).toInteger());
        row.to = static_cast<quint32>(r.value(QStringLiteral("to")).toInteger());
        row.label = r.value(QStringLiteral("label")).toString();
        g.rows.append(row);
    }
    if (g.space.isEmpty() || g.columns <= 0)
        return MemoryGrid{};
    static const char* const kNames[MemoryGrid::kKinds] = {"executed", "written", "read"};
    const QJsonObject grid = o.value(QStringLiteral("grid")).toObject();
    const QJsonObject max = o.value(QStringLiteral("max")).toObject();
    for (int k = 0; k < MemoryGrid::kKinds; ++k)
    {
        const QJsonValue kind = grid.value(QLatin1String(kNames[k]));
        if (!kind.isArray())
            continue;
        const QJsonArray rows = kind.toArray();
        QVector<quint32>& cells = g.cells[k];
        cells.fill(0, static_cast<qsizetype>(g.rows.size()) * g.columns);
        // A row with nothing comes as an empty list
        for (int r = 0; r < rows.size() && r < g.rows.size(); ++r)
        {
            const QJsonArray counts = rows[r].toArray();
            for (int c = 0; c < counts.size() && c < g.columns; ++c)
                cells[r * g.columns + c] = static_cast<quint32>(counts[c].toInteger());
        }
        g.max[k] = static_cast<quint32>(max.value(QLatin1String(kNames[k])).toInteger());
    }
    return g;
}

MemoryMap::MemoryMap(Session& session, Connection& connection, QObject* parent)
    : QObject(parent), _session(session), _connection(connection)
{
    _settle.setSingleShot(true);
    _settle.setInterval(kSettleMs);
    connect(&_settle, &QTimer::timeout, this, &MemoryMap::Pump);
    connect(&_session, &Session::changed, this, &MemoryMap::OnSessionChanged);
}

QString MemoryMap::Key() const
{
    const Position& pos = _session.GetPosition();
    if (!_session.Attached() || !pos.valid || !pos.history)
        return {};
    // Another branch, a branch table change, the history's ends, the choices: another grid
    return QStringLiteral("%1/%2/%3/%4/%5/%6/%7/%8")
        .arg(_session.Generation())
        .arg(pos.branchId)
        .arg(_session.BranchRevision())
        .arg(pos.first)
        .arg(pos.end)
        .arg(_space)
        .arg(_rows)
        .arg(_pageRows);
}

QString MemoryMap::Waiting() const
{
    if (!_session.Attached() || !_session.GetPosition().history)
        return QStringLiteral("no history");
    // A play reads on (owner, 2026-12-05: the map follows a page turn): the verb reads the index only, a window and
    // the page after it in a few ms, the play held that long once per two pages. A recording grows the index: later
    if (_session.Recording())
        return QStringLiteral("recording: read after a pause");
    return {};
}

void MemoryMap::OnSessionChanged(unsigned changes)
{
    if (_session.Generation() != _generation)
    {
        // Another attach: a call of the old one never answers here, so it no longer holds the next ones back
        _generation = _session.Generation();
        _inFlight = false;
    }
    if (!(changes & (Session::kPositionChange | Session::kBranchesChange | Session::kAttachedChange |
                     Session::kRunStateChange | Session::kSpeedChange)))
        return;
    if (_session.Recording())
        return;
    if (!_gridKey.isEmpty() && _gridKey != Key())
    {
        _grid = {};
        ++_answers;
        _gridKey.clear();
        _askedFrom = _askedTo = -1;
        _askedColumns = 0;
        emit changed();
    }
    Pump();  // a pause: what waited for it goes now (Pump asks only for what is missing)
}

void MemoryMap::Want(qint64 from, qint64 to, int columns)
{
    if (from == _wantFrom && to == _wantTo && columns == _wantColumns)
        return;
    _wantFrom = from;
    _wantTo = to;
    _wantColumns = columns;
    if (columns > 0 && to >= from)
        _settle.start();  // a zoom or a pan settles first
}

void MemoryMap::Reset()
{
    // Another grid: the old one goes, the window is asked again with the new choices
    _grid = {};
    _gridKey.clear();
    _askedColumns = 0;
    ++_answers;
    emit changed();
    Pump();
}

void MemoryMap::SetSpace(const QString& space)
{
    if (space != _space && space != QLatin1String("auto"))
        _answeredSpace = space;
    if (space == _space)
        return;
    _space = space;
    Reset();
}

void MemoryMap::SetRows(int rows)
{
    rows = std::clamp(rows, 1, 1024);
    if (rows == _rows)
        return;
    _rows = rows;
    Reset();
}

void MemoryMap::SetPageRows(int rows)
{
    rows = std::clamp(rows, 1, 1024);
    if (rows == _pageRows)
        return;
    _pageRows = rows;
    Reset();
}

void MemoryMap::Pump()
{
    if (_inFlight || !Waiting().isEmpty() || _wantColumns <= 0 || _settle.isActive())
        return;
    const QString key = Key();
    if (key.isEmpty())
        return;
    const Position& pos = _session.GetPosition();
    const qint64 lastFrame = std::max(pos.first, pos.end - 1);
    const qint64 wantFrom = std::max(_wantFrom, pos.first);
    const qint64 wantTo = std::min(_wantTo, lastFrame);
    if (wantTo < wantFrom)
        return;
    // A window already answered at about this resolution covers it: nothing to ask. While the machine goes, the page
    // it goes to next counts as wanted too, so the grid is there before the view turns to it
    const double wanted = static_cast<double>(wantTo - wantFrom + 1) / std::max(1, _wantColumns);
    const qint64 span = wantTo - wantFrom + 1;
    const bool going = _session.MachineRunning() || _session.Playing() || _session.Speed() != 0;
    const bool backwards = _session.Speed() < 0;
    const qint64 needFrom = going && backwards ? std::max(pos.first, wantFrom - span) : wantFrom;
    const qint64 needTo = going && !backwards ? std::min(lastFrame, wantTo + span) : wantTo;
    if (_gridKey == key && _askedColumns > 0 && _askedFrom <= needFrom && _askedTo >= needTo)
    {
        const double asked = static_cast<double>(_askedTo - _askedFrom + 1) / _askedColumns;
        if (asked <= wanted * 1.5 && asked >= wanted / 1.5)
            return;
    }
    // The view and the page after it (the one a play turns to; before it, a play backwards), at the view's resolution
    const qint64 from = backwards ? std::max(pos.first, wantFrom - span) : wantFrom;
    const qint64 to = backwards ? wantTo : std::min(lastFrame, wantTo + span);
    const auto columns = static_cast<qint64>(std::max(1, _wantColumns)) * (to - from + 1) / span;
    const int limit = static_cast<int>(std::clamp<qint64>(columns, 1, kMaxColumns));
    _askedFrom = from;
    _askedTo = to;
    _askedColumns = limit;
    _inFlight = true;
    ++_requests;
    const quint64 generation = _session.Generation();
    QString tail = QStringLiteral("ttd/activity?from_frame=%1&to_frame=%2&columns=%3&rows=%4&page_rows=%5")
                       .arg(from)
                       .arg(to)
                       .arg(limit)
                       .arg(_rows)
                       .arg(_pageRows);
    if (_space != QLatin1String("auto"))
        tail += QStringLiteral("&space=") + _space;
    _connection.Call(QStringLiteral("GET"), _session.Route(tail), QJsonValue(),
                     [this, generation, key](int status, const QJsonValue& body) {
                         if (generation != _session.Generation())
                             return;
                         _inFlight = false;
                         ++_answers;
                         if (status >= 200 && status < 300)
                         {
                             _grid = ParseActivity(body);
                             if (!_grid.space.isEmpty())
                                 _answeredSpace = _grid.space;
                             _error.clear();
                         }
                         else
                         {
                             _grid = {};
                             _error = body.toObject().value(QStringLiteral("message")).toString();
                             if (_error.isEmpty())
                                 _error = QStringLiteral("HTTP %1").arg(status);
                         }
                         _gridKey = key;  // a refusal is not asked again for this window
                         emit changed();
                         Pump();
                     });
}

}  // namespace studio
