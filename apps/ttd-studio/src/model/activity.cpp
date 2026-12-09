#include "model/activity.h"

#include "model/session.h"
#include "net/connection.h"

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace studio
{
namespace
{
/// The bucket and phase facts the Counters block can draw (design of the verb, §3), with the fact that empties them
struct Fixed
{
    const char* id;
    const char* label;
    const char* fact;
};
constexpr Fixed kFixed[] = {
    {"out", "OUT", "ports"},
    {"in", "IN", "ports"},
    {"border_changes", "border changes", ""},
    {"beeper_toggles", "beeper", "ports"},
    {"sectors", "sectors", ""},
    {"paging_changes", "paging", ""},
    {"ram_pieces", "RAM changed", ""},
    {"screen_frames", "screen frames", "screen"},
    {"halted_frames", "HALT frames", "halt"},
    {"key_events", "key events", ""},
    {"vectors", "INT vectors", ""},
};

Facts ParseFacts(const QJsonObject& o, const QStringList& devices)
{
    Facts f;
    f.from = o.value("frame_start").toInteger(0);
    f.to = o.value("frame_end").toInteger(f.from);
    for (const QJsonValue& t : o.value("tags").toArray())
        f.tags.append(t.toString());
    for (const Fixed& c : kFixed)
        f.values.insert(QString::fromLatin1(c.id), o.value(QLatin1String(c.id)).toDouble(0));
    for (const QJsonValue& d : o.value("devices").toArray())
    {
        const QJsonObject dev = d.toObject();
        if (!dev.contains("device"))
            continue;  // a media slot, a device region or a state blob
        const int index = dev.value("device").toInt(-1);
        if (index < 0 || index >= devices.size())
            continue;
        f.values.insert(QStringLiteral("out:") + devices[index], dev.value("out").toDouble(0));
        f.values.insert(QStringLiteral("in:") + devices[index], dev.value("in").toDouble(0));
    }
    return f;
}
}  // namespace

TimelineAnswer ParseTimeline(const QJsonValue& body)
{
    const QJsonObject o = body.toObject();
    TimelineAnswer a;
    for (const QJsonValue& d : o.value("devices").toArray())
        a.devices.append(d.toObject().value("name").toString());
    for (const QJsonValue& m : o.value("missing").toArray())
        a.missing.append(m.toObject().value("fact").toString());
    for (const QJsonValue& p : o.value("phases").toArray())
        a.phases.append(ParseFacts(p.toObject(), a.devices));
    for (const QJsonValue& b : o.value("buckets").toArray())
        a.buckets.append(ParseFacts(b.toObject(), a.devices));
    a.from = o.value("from_frame").toInteger(-1);
    a.to = o.value("to_frame").toInteger(-1);
    return a;
}

QStringList ShortDeviceNames(const QStringList& devices)
{
    QStringList shorts;
    for (const QString& name : devices)
    {
        QString s = name;
        const qsizetype paren = s.indexOf(QLatin1String(" ("));
        if (paren > 0)
            s = s.left(paren);
        const QStringList parts = s.split(QStringLiteral(" / "));
        if (parts.size() > 1)
        {
            const QString last = parts.last().section(QLatin1Char(' '), -1);
            s = last == parts.first() ? parts.first() : parts.first() + QLatin1Char(' ') + last;
        }
        shorts.append(s.trimmed());
    }
    for (qsizetype i = 0; i < shorts.size(); ++i)
        if (shorts.count(shorts[i]) > 1)
        {
            const QString shared = shorts[i];
            for (qsizetype j = 0; j < shorts.size(); ++j)
                if (shorts[j] == shared)
                    shorts[j] = devices[j];
        }
    return shorts;
}

QVector<CounterDef> CounterCatalog(const QStringList& devices)
{
    QVector<CounterDef> list;
    for (const Fixed& c : kFixed)
        list.append({QString::fromLatin1(c.id), QString::fromLatin1(c.label), QString::fromLatin1(c.fact),
                     QString::fromLatin1(c.label)});
    const QStringList shorts = ShortDeviceNames(devices);
    for (qsizetype i = 0; i < devices.size(); ++i)
        list.append({QStringLiteral("out:") + devices[i], QStringLiteral("OUT ") + shorts[i], QStringLiteral("ports"),
                     QStringLiteral("OUT ") + devices[i]});
    for (qsizetype i = 0; i < devices.size(); ++i)
        list.append({QStringLiteral("in:") + devices[i], QStringLiteral("IN ") + shorts[i], QStringLiteral("ports"),
                     QStringLiteral("IN ") + devices[i]});
    return list;
}

QStringList DefaultCounters(const TimelineAnswer& answer)
{
    QStringList ids;
    for (const QString& d : answer.devices)
    {
        const QString id = QStringLiteral("out:") + d;
        if (std::any_of(answer.buckets.begin(), answer.buckets.end(),
                        [&id](const Facts& f) { return f.values.value(id) > 0; }))
            ids.append(id);
    }
    ids.append(QStringLiteral("ram_pieces"));
    ids.append(QStringLiteral("screen_frames"));
    return ids;
}

QString CounterLabel(const QString& id, const QStringList& devices, bool full)
{
    for (const CounterDef& c : CounterCatalog(devices))
        if (c.id == id)
            return full ? c.title : c.label;
    // A device of another model's port map: still named
    if (id.startsWith(QLatin1String("out:")))
        return QStringLiteral("OUT ") + id.mid(4);
    if (id.startsWith(QLatin1String("in:")))
        return QStringLiteral("IN ") + id.mid(3);
    return {};
}

QString CounterMissing(const QString& id, const TimelineAnswer& answer)
{
    for (const CounterDef& c : CounterCatalog(answer.devices))
        if (c.id == id)
        {
            if (!c.fact.isEmpty() && answer.missing.contains(c.fact))
                return c.fact == QLatin1String("ports") ? QStringLiteral("no port journal")
                                                        : QStringLiteral("not recorded (%1)").arg(c.fact);
            return {};
        }
    if (id.startsWith(QLatin1String("out:")) || id.startsWith(QLatin1String("in:")))
        return answer.missing.contains(QLatin1String("ports")) ? QStringLiteral("no port journal")
                                                               : QStringLiteral("no such device here");
    return {};
}

Activity::Activity(Session& session, Connection& connection, QObject* parent)
    : QObject(parent), _session(session), _connection(connection)
{
    _settle.setSingleShot(true);
    _settle.setInterval(kSettleMs);
    connect(&_settle, &QTimer::timeout, this, &Activity::Pump);
    connect(&_session, &Session::changed, this, &Activity::OnSessionChanged);
}

QString Activity::LineageKey() const
{
    const Position& pos = _session.GetPosition();
    if (!_session.Attached() || !pos.valid || !pos.history)
        return {};
    // Another branch, a branch table change (a lineage cut back), the history's ends: other frames
    return QStringLiteral("%1/%2/%3/%4/%5")
        .arg(_session.Generation())
        .arg(pos.branchId)
        .arg(_session.BranchRevision())
        .arg(pos.first)
        .arg(pos.end);
}

QString Activity::Waiting() const
{
    if (!_session.Attached() || !_session.GetPosition().history)
        return QStringLiteral("no history");
    if (_session.Recording())
        return QStringLiteral("recording: read after a pause");
    // The machine first (owner, 2026-12-04): the verb holds it for the whole call (a lineage's buckets: hundreds of ms,
    // the play frozen that long)
    if (_session.MachineRunning() || _session.Playing() || _session.Speed() != 0)
        return QStringLiteral("playing: read after a pause");
    return {};
}

void Activity::OnSessionChanged(unsigned changes)
{
    if (_session.Generation() != _generation)
    {
        // Another attach (the emulator restarted, the link dropped and came back): a call of the old one never
        // answers here (its reply is dropped), so it no longer holds the next ones back
        _generation = _session.Generation();
        _inFlight = false;
    }
    if (!(changes & (Session::kPositionChange | Session::kBranchesChange | Session::kAttachedChange |
                     Session::kRunStateChange | Session::kSpeedChange)))
        return;
    // While recording the end grows every frame: the lineage is the one that stops growing
    if (_session.Recording())
        return;
    const QString key = LineageKey();
    if (key == _lineage)
    {
        Pump();  // a pause: what waited for it goes now (Pump asks only for what is missing)
        return;
    }
    _lineage = key;
    bool dropped = false;
    if (!_phasesKey.isEmpty() && _phasesKey != key)
    {
        _phases = {};
        _phasesKey.clear();
        dropped = true;
    }
    if (!_bucketsKey.isEmpty() && _bucketsKey != key)
    {
        _buckets = {};
        _defaultCounters = DefaultCounters(_buckets);
        _bucketsKey.clear();
        _askedFrom = _askedTo = -1;
        _askedColumns = 0;
        dropped = true;
    }
    if (dropped)
        emit changed();
    Pump();
}

void Activity::WantPhases(bool want)
{
    if (want == _wantPhases)
        return;
    _wantPhases = want;
    if (want)
        Pump();
}

void Activity::WantBuckets(qint64 from, qint64 to, int columns)
{
    if (from == _wantFrom && to == _wantTo && columns == _wantColumns)
        return;
    _wantFrom = from;
    _wantTo = to;
    _wantColumns = columns;
    if (columns > 0 && to >= from)
        _settle.start();  // a zoom or a pan settles first
}

void Activity::Pump()
{
    if (_inFlight || !Waiting().isEmpty())
        return;
    const QString key = LineageKey();
    if (key.isEmpty())
        return;
    _lineage = key;
    const quint64 generation = _session.Generation();
    // The phases first (a small answer, the whole lineage), then the window of the counters
    if (_wantPhases && _phasesKey != key)
    {
        _inFlight = true;
        ++_requests;
        _connection.Call(QStringLiteral("GET"), _session.Route(QStringLiteral("ttd/timeline")), QJsonValue(),
                         [this, generation, key](int status, const QJsonValue& body) {
                             if (generation != _session.Generation())
                                 return;
                             _inFlight = false;
                             _phases = status >= 200 && status < 300 ? ParseTimeline(body) : TimelineAnswer{};
                             _phasesKey = key;  // a refusal is not asked again for this lineage
                             emit changed();
                             Pump();
                         });
        return;
    }
    if (_wantColumns <= 0 || _settle.isActive())
        return;
    const Position& pos = _session.GetPosition();
    const qint64 lastFrame = std::max(pos.first, pos.end - 1);
    const qint64 wantFrom = std::max(_wantFrom, pos.first);
    const qint64 wantTo = std::min(_wantTo, lastFrame);
    if (wantTo < wantFrom)
        return;
    // A window already answered at about this resolution covers it: nothing to ask (a pan inside it, a play's page)
    const double wanted = static_cast<double>(wantTo - wantFrom + 1) / std::max(1, _wantColumns);
    if (_bucketsKey == key && _askedColumns > 0 && _askedFrom <= wantFrom && _askedTo >= wantTo)
    {
        const double asked = static_cast<double>(_askedTo - _askedFrom + 1) / _askedColumns;
        if (asked <= wanted * 1.5 && asked >= wanted / 1.5)
            return;
    }
    // The view and the page after it (the one a play turns to), at the view's resolution: asked while the machine
    // stands, so a page turn during a play has its counters (the machine is not held while it plays)
    const qint64 from = wantFrom;
    const qint64 to = std::min(lastFrame, wantTo + (wantTo - wantFrom + 1));
    const auto columns = static_cast<qint64>(std::max(1, _wantColumns)) * (to - from + 1) / (wantTo - wantFrom + 1);
    const int limit = static_cast<int>(std::clamp<qint64>(columns, 1, kMaxBuckets));
    // The same call answered for this lineage: its answer is the best there is (a view wider than kMaxBuckets * 3 px
    // stays coarser than wanted; it was asked again on every answer)
    if (_bucketsKey == key && from == _askedFrom && to == _askedTo && limit == _askedColumns)
        return;
    _askedFrom = from;
    _askedTo = to;
    _askedColumns = limit;
    _inFlight = true;
    ++_requests;
    const QString path = _session.Route(QStringLiteral("ttd/timeline?from_frame=%1&to_frame=%2&buckets=true&limit=%3")
                                            .arg(from)
                                            .arg(to)
                                            .arg(limit));
    _connection.Call(QStringLiteral("GET"), path, QJsonValue(), [this, generation, key](int status, const QJsonValue& body) {
        if (generation != _session.Generation())
            return;
        _inFlight = false;
        if (status >= 200 && status < 300)
        {
            _buckets = ParseTimeline(body);
            _buckets.phases.clear();  // the window's phases: the Phases block reads the lineage's own
        }
        else
            _buckets = {};
        _defaultCounters = DefaultCounters(_buckets);
        _bucketsKey = key;
        emit changed();
        Pump();
    });
}

}  // namespace studio
