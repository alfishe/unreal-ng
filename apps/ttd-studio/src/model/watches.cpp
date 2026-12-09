#include "model/watches.h"

#include "model/session.h"
#include "net/connection.h"

#include <QJsonArray>
#include <QStringList>
#include <QUrl>

#include <algorithm>

namespace studio
{
namespace
{
const QString kWatchesTopic = QStringLiteral("ttd.watches");

bool Ok(int status)
{
    return status >= 200 && status < 300;
}

QString ErrorOf(int status, const QJsonValue& body)
{
    const QString message = body.toObject().value("message").toString();
    return message.isEmpty() ? QStringLiteral("HTTP %1").arg(status) : message;
}
}  // namespace

/// region <WatchDef>

QJsonObject WatchDef::ToJson() const
{
    QJsonObject o{{"name", name}, {"space", space},   {"address", address}, {"size", size},
                  {"signed", isSigned}, {"format", format}, {"view", view}};
    if (page >= 0)
        o.insert("page", page);
    return o;
}

QString WatchDef::Where() const
{
    const QString at = QStringLiteral("#%1").arg(address, space == QLatin1String("cpu") ? 4 : 1, 16, QLatin1Char('0')).toUpper();
    if (space == QLatin1String("cpu"))
        return at;
    return (page >= 0 ? space + QString::number(page) : space) + QLatin1Char(' ') + at;
}

qint64 WatchDef::Value(int lo, int hi) const
{
    qint64 v = size == 2 ? ((hi & 0xFF) << 8) | (lo & 0xFF) : (lo & 0xFF);
    if (isSigned)
    {
        const qint64 top = size == 2 ? 0x8000 : 0x80;
        if (v & top)
            v -= top * 2;
    }
    return v;
}

QString WatchDef::Text(qint64 value) const
{
    const qint64 mask = size == 2 ? 0xFFFF : 0xFF;
    if (format == QLatin1String("hex"))
        return QStringLiteral("#%1").arg(value & mask, size * 2, 16, QLatin1Char('0')).toUpper();
    if (format == QLatin1String("bin"))
        return QStringLiteral("%") + QStringLiteral("%1").arg(value & mask, size * 8, 2, QLatin1Char('0'));
    return QString::number(value);
}

bool WatchDef::operator==(const WatchDef& other) const
{
    return name == other.name && space == other.space && address == other.address && page == other.page &&
           size == other.size && isSigned == other.isSigned && format == other.format && view == other.view;
}

QVector<WatchLabel> ParseLabels(const QJsonValue& body)
{
    QVector<WatchLabel> out;
    for (const QJsonValue& item : body.toObject().value("labels").toArray())
    {
        const QJsonObject o = item.toObject();
        const QString name = o.value("name").toString();
        if (name.isEmpty() || !o.value("address").isDouble())
            continue;
        out.append({name, o.value("address").toInt() & 0xFFFF});
    }
    std::sort(out.begin(), out.end(), [](const WatchLabel& a, const WatchLabel& b) {
        const int c = a.name.compare(b.name, Qt::CaseInsensitive);
        return c != 0 ? c < 0 : a.name < b.name;
    });
    return out;
}

const WatchLabel* FindLabel(const QVector<WatchLabel>& labels, const QString& name)
{
    const QString n = name.trimmed();
    if (n.isEmpty())
        return nullptr;
    const WatchLabel* folded = nullptr;
    for (const WatchLabel& l : labels)
    {
        if (l.name == n)
            return &l;
        if (folded == nullptr && l.name.compare(n, Qt::CaseInsensitive) == 0)
            folded = &l;
    }
    return folded;
}

const WatchLabel* LabelAt(const QVector<WatchLabel>& labels, int address)
{
    for (const WatchLabel& l : labels)
        if (l.address == address)
            return &l;
    return nullptr;
}

QVector<WatchDef> ParseWatches(const QJsonValue& body)
{
    QVector<WatchDef> list;
    for (const QJsonValue& item : body.toObject().value("watches").toArray())
    {
        const QJsonObject o = item.toObject();
        WatchDef w;
        w.name = o.value("name").toString();
        w.space = o.value("space").toString(QStringLiteral("cpu"));
        w.address = o.value("address").toInt();
        w.page = o.value("page").isDouble() ? o.value("page").toInt() : -1;
        w.size = o.value("size").toInt(1) == 2 ? 2 : 1;
        w.isSigned = o.value("signed").toBool();
        w.format = o.value("format").toString(QStringLiteral("dec"));
        w.view = o.value("view").toString(QStringLiteral("values"));
        w.range = o.value("range").toString();
        if (!w.name.isEmpty())
            list.append(w);
    }
    return list;
}

QJsonObject WatchChanges(const WatchDef& from, const WatchDef& to)
{
    QJsonObject o;
    if (to.name != from.name)
        o.insert("new_name", to.name);
    if (to.space != from.space)
        o.insert("space", to.space);
    if (to.address != from.address)
        o.insert("address", to.address);
    if (to.page != from.page)
        o.insert("page", to.page);
    if (to.size != from.size)
        o.insert("size", to.size);
    if (to.isSigned != from.isSigned)
        o.insert("signed", to.isSigned);
    if (to.format != from.format)
        o.insert("format", to.format);
    if (to.view != from.view)
        o.insert("view", to.view);
    return o;
}

/// endregion </WatchDef>

int WatchSeries::RunAt(qint64 frame) const
{
    const auto it = std::upper_bound(frames.begin(), frames.end(), frame);
    return static_cast<int>(it - frames.begin()) - 1;
}

bool WatchSeries::At(qint64 frame, qint64& value) const
{
    const int run = RunAt(frame);
    if (run < 0)
        return false;
    value = values[run];
    return true;
}

Watches::Watches(Session& session, Connection& connection, QObject* parent)
    : QObject(parent), _session(session), _connection(connection)
{
    _connection.Subscribe({kWatchesTopic}, 30);   // one rate for the socket: the session's
    connect(&_connection, &Connection::topicState, this, &Watches::OnTopic);
    connect(&_session, &Session::changed, this, &Watches::OnSessionChanged);
}

int Watches::Find(const QString& name) const
{
    for (int i = 0; i < _list.size(); ++i)
        if (_list[i].name == name)
            return i;
    return -1;
}

bool Watches::ValueAt(int i, qint64 frame, qint64& value) const
{
    if (i < 0 || i >= _series.size() || (_readTo >= 0 && frame > _readTo && _cut))
        return false;
    return _series[i].At(frame, value);
}

void Watches::ReadLabels()
{
    if (!_session.Attached() || _labelsInFlight)
        return;
    _labelsInFlight = true;
    const quint64 attach = _session.Generation();
    _connection.Call("GET", _session.Route(QStringLiteral("labels")), QJsonValue(),
                     [this, attach](int status, const QJsonValue& body) {
                         if (attach != _session.Generation())
                             return;
                         _labelsInFlight = false;
                         if (!Ok(status))
                             return;  // no symbols: the address field takes numbers only
                         _labels = ParseLabels(body);
                         emit labelsChanged();
                     });
}

void Watches::Clear()
{
    _generation++;
    _labels.clear();
    _labelsInFlight = false;
    const bool had = !_list.isEmpty() || !_series.isEmpty();
    _list.clear();
    _series.clear();
    _revision = -1;
    _listInFlight = _listAgain = _seriesInFlight = _seriesAgain = false;
    _readTo = _askedEnd = -1;
    _askedBranch = -2;
    _askedBranchRevision = -1;
    _askedState.clear();
    _cut = false;
    _stale = false;
    if (had)
        emit changed();
}

void Watches::OnSessionChanged(unsigned changes)
{
    if (changes & Session::kAttachedChange)
    {
        Clear();
        if (_session.Attached())
            ReadList();
        return;
    }
    if (!(changes & (Session::kPositionChange | Session::kBranchesChange)) || _list.isEmpty())
        return;
    const Position& pos = _session.GetPosition();
    if (!pos.valid || !pos.history)
    {
        if (!_series.isEmpty() || _readTo >= 0)
        {
            _generation++;
            _series.clear();
            _seriesInFlight = _seriesAgain = false;
            _readTo = -1;
            _askedBranch = -2;
            emit changed();
        }
        return;
    }
    // The values follow the lineage: another branch, the branch table changed, a recording paused or ended, grew
    if (pos.branchId != _askedBranch || _session.BranchRevision() != _askedBranchRevision || pos.state != _askedState ||
        (_session.Recording() && pos.end >= _askedEnd + kEveryFrames))
        ReadSeries();
}

void Watches::OnTopic(const QString& topic, const QString& instance, const QJsonValue& value)
{
    if (topic != kWatchesTopic || !_session.Attached() || instance != _session.Instance())
        return;
    const qint64 revision = value.toObject().value("revision").toInteger(-1);
    if (revision != _revision)
        ReadList();
}

void Watches::ReadList()
{
    if (!_session.Attached())
        return;
    if (_listInFlight)
    {
        _listAgain = true;
        return;
    }
    _listInFlight = true;
    const quint64 attach = _session.Generation();
    _connection.Call(QStringLiteral("GET"), _session.Route(QStringLiteral("ttd/watches")), QJsonValue(),
                     [this, attach](int status, const QJsonValue& body) {
                         if (attach != _session.Generation())
                             return;
                         _listInFlight = false;
                         if (Ok(status))
                             ApplyList(body);
                         if (_listAgain)
                         {
                             _listAgain = false;
                             ReadList();
                         }
                     });
}

void Watches::ApplyList(const QJsonValue& body)
{
    _revision = body.toObject().value("revision").toInteger(_revision);
    const QVector<WatchDef> list = ParseWatches(body);
    if (list == _list)
        return;
    // The ranges changed (or their order): the values are read again; a change of the look only keeps them
    bool sameRanges = list.size() == _list.size();
    for (int i = 0; sameRanges && i < list.size(); ++i)
        sameRanges = list[i].range == _list[i].range && list[i].isSigned == _list[i].isSigned;
    _list = list;
    if (!sameRanges)
    {
        // A walk in flight reads the old ranges: its answers are dropped (the generation), a new walk starts
        _generation++;
        _seriesInFlight = _seriesAgain = false;
        _series.clear();
        _readTo = -1;
        _cut = false;
        ReadSeries();
    }
    emit changed();
}

void Watches::ReadSeries()
{
    const Position& pos = _session.GetPosition();
    if (!_session.Attached() || !pos.valid || !pos.history || _list.isEmpty())
        return;
    if (!_wanted)
    {
        _stale = true;
        return;
    }
    _stale = false;
    _askedBranch = pos.branchId;
    _askedBranchRevision = _session.BranchRevision();
    _askedState = pos.state;
    _askedEnd = pos.end;
    if (_seriesInFlight)
    {
        _seriesAgain = true;
        return;
    }
    _seriesInFlight = true;
    _generation++;
    ReadPage(-1, 0);
}

void Watches::SetWanted(bool wanted)
{
    if (wanted == _wanted)
        return;
    _wanted = wanted;
    if (_wanted && _stale)
        ReadSeries();
}

void Watches::ReadPage(qint64 from, int page)
{
    QStringList ranges;
    for (const WatchDef& w : _list)
        ranges.append(w.range);
    QJsonObject body{{"ranges", ranges.join(QStringLiteral(", "))},
                     {"changes_only", true},
                     {"format", QStringLiteral("values")},
                     {"limit", kRowsPerPage}};
    if (from >= 0)
        body.insert("from_frame", from);
    _requests++;
    const quint64 generation = _generation;
    const quint64 attach = _session.Generation();
    _connection.Call(QStringLiteral("POST"), _session.Route(QStringLiteral("ttd/memory-series")), body,
                     [this, generation, attach, page](int status, const QJsonValue& reply) {
                         if (generation != _generation || attach != _session.Generation())
                             return;
                         if (Ok(status))
                         {
                             _error.clear();
                             OnPage(reply, page);
                             return;
                         }
                         _seriesInFlight = false;
                         _error = ErrorOf(status, reply);
                         if (status == 404 && !_series.isEmpty())
                             _series.clear();   // no history (any more)
                         emit changed();
                         if (_seriesAgain)
                         {
                             _seriesAgain = false;
                             ReadSeries();
                         }
                     });
}

void Watches::OnPage(const QJsonValue& reply, int page)
{
    const QJsonObject o = reply.toObject();
    // The first page starts the tracks anew; the next ones go on from them (a page's first row repeats a value)
    QVector<WatchSeries> series = page == 0 ? QVector<WatchSeries>(_list.size()) : _series;
    series.resize(_list.size());
    for (const QJsonValue& rowValue : o.value("rows").toArray())
    {
        const QJsonObject row = rowValue.toObject();
        const qint64 frame = row.value("frame").toInteger();
        const QJsonArray data = row.value("data").toArray();
        for (int i = 0; i < _list.size() && i < data.size(); ++i)
        {
            const QJsonArray bytes = data[i].toArray();
            const qint64 v = _list[i].Value(bytes.size() > 0 ? bytes[0].toInt() : 0, bytes.size() > 1 ? bytes[1].toInt() : 0);
            WatchSeries& s = series[i];
            if (!s.values.isEmpty() && s.values.last() == v)
                continue;
            if (s.values.isEmpty())
                s.min = s.max = v;
            s.min = std::min(s.min, v);
            s.max = std::max(s.max, v);
            s.frames.append(frame);
            s.values.append(v);
        }
    }
    const bool more = o.value("truncated").toBool();
    _series = series;
    _readTo = more ? o.value("next_from_frame").toInteger() - 1 : o.value("last_frame").toInteger(_askedEnd);
    _cut = more && page + 1 >= kMaxPages;
    if (more && !_cut && !_seriesAgain)
    {
        ReadPage(o.value("next_from_frame").toInteger(), page + 1);
        emit changed();
        return;
    }
    _seriesInFlight = false;
    emit changed();
    if (_seriesAgain)
    {
        _seriesAgain = false;
        ReadSeries();
    }
}

/// region <Edits>

void Watches::Edit(const QString& method, const QString& tail, const QJsonObject& body)
{
    if (!_session.Attached())
        return;
    const quint64 attach = _session.Generation();
    _connection.Call(method, _session.Route(tail), body.isEmpty() ? QJsonValue() : QJsonValue(body),
                     [this, attach](int status, const QJsonValue& reply) {
                         if (attach != _session.Generation())
                             return;
                         if (!Ok(status))
                         {
                             _error = ErrorOf(status, reply);
                             emit changed();
                             return;
                         }
                         _error.clear();
                         ApplyList(reply);
                     });
}

void Watches::Add(const WatchDef& watch, int position)
{
    QJsonObject body = watch.ToJson();
    if (position >= 0)
        body.insert("position", position);
    Edit(QStringLiteral("POST"), QStringLiteral("ttd/watches"), body);
}

void Watches::Update(const QString& name, const QJsonObject& changes)
{
    Edit(QStringLiteral("PATCH"), QStringLiteral("ttd/watches/") + QString::fromLatin1(QUrl::toPercentEncoding(name)),
         changes);
}

void Watches::Remove(const QString& name)
{
    Edit(QStringLiteral("DELETE"), QStringLiteral("ttd/watches/") + QString::fromLatin1(QUrl::toPercentEncoding(name)),
         {});
}

void Watches::Move(const QString& name, int position)
{
    Edit(QStringLiteral("POST"),
         QStringLiteral("ttd/watches/") + QString::fromLatin1(QUrl::toPercentEncoding(name)) + QStringLiteral("/move"),
         QJsonObject{{"position", position}});
}

/// endregion </Edits>

}  // namespace studio
