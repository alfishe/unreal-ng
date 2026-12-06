#include "model/finder.h"

#include "model/session.h"
#include "net/connection.h"

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>

namespace studio
{
namespace
{
bool Ok(int status)
{
    return status >= 200 && status < 300;
}

QString ReplyError(int status, const QJsonValue& body)
{
    if (status == 0)
        return QStringLiteral("not connected");
    const QJsonObject o = body.toObject();
    QString text = o.value("message").toString();
    if (text.isEmpty())
        text = o.value("error").toString();
    return text.isEmpty() ? QStringLiteral("HTTP %1").arg(status) : text;
}

bool Before(const FoundHit& a, const FoundHit& b)
{
    if (a.frame != b.frame)
        return a.frame < b.frame;
    if (a.tinframe != b.tinframe)
        return a.tinframe < b.tinframe;
    return a.pc < b.pc;
}

/// A number field: decimal or hex as typed; "" when it is empty, false when it is not a number
bool AddNumber(QUrlQuery& q, const char* name, const QString& text, QString* error, const char* what)
{
    if (text.trimmed().isEmpty())
        return true;
    qint64 v = 0;
    if (!ParseNumber(text, v))
    {
        if (error)
            *error = QStringLiteral("%1: not a number").arg(QLatin1String(what));
        return false;
    }
    q.addQueryItem(QLatin1String(name), QString::number(v));
    return true;
}

/// The page field: 0..255 or rom ("" none)
bool AddPage(QUrlQuery& q, const QString& text, QString* error)
{
    const QString t = text.trimmed();
    if (t.isEmpty())
        return true;
    if (t.compare(QLatin1String("rom"), Qt::CaseInsensitive) == 0)
    {
        q.addQueryItem(QStringLiteral("phys_page"), QStringLiteral("rom"));
        return true;
    }
    qint64 v = 0;
    if (!ParseNumber(t, v) || v > 255)
    {
        if (error)
            *error = QStringLiteral("page: 0..255 or rom");
        return false;
    }
    q.addQueryItem(QStringLiteral("phys_page"), QString::number(v));
    return true;
}

/// " RAM 5", " ROM" for the description ("" no page)
QString PageText(const QString& page)
{
    const QString t = page.trimmed();
    if (t.isEmpty())
        return {};
    return t.compare(QLatin1String("rom"), Qt::CaseInsensitive) == 0 ? QStringLiteral(" ROM")
                                                                      : QStringLiteral(" RAM ") + t;
}
}  // namespace

bool ParseNumber(const QString& text, qint64& value)
{
    QString t = text.trimmed();
    int base = 10;
    if (t.startsWith(QLatin1Char('#')) || t.startsWith(QLatin1Char('$')))
    {
        t = t.mid(1);
        base = 16;
    }
    else if (t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
    {
        t = t.mid(2);
        base = 16;
    }
    else if (t.endsWith(QLatin1Char('h'), Qt::CaseInsensitive) && t.size() > 1)
    {
        t.chop(1);
        base = 16;
    }
    if (t.isEmpty())
        return false;
    bool ok = false;
    value = t.toLongLong(&ok, base);
    return ok && value >= 0;
}

QUrlQuery FindQuery::Params(QString* error) const
{
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("kind"), kind);
    const auto fail = [&q] {
        q.clear();
        return q;
    };
    if (kind == QLatin1String("mem"))
    {
        if (addr.trimmed().isEmpty())
        {
            if (error)
                *error = QStringLiteral("an address is needed");
            return fail();
        }
        if (!AddNumber(q, "addr", addr, error, "address") || !AddPage(q, page, error))
            return fail();
        q.addQueryItem(QStringLiteral("cond"), cond);
        if (cond == QLatin1String("equals") || cond == QLatin1String("becomes") || cond == QLatin1String("differs"))
        {
            if (value.trimmed().isEmpty())
            {
                if (error)
                    *error = QStringLiteral("a value is needed");
                return fail();
            }
            if (!AddNumber(q, "value", value, error, "value"))
                return fail();
        }
        if (cond == QLatin1String("bit_set") || cond == QLatin1String("bit_clear"))
            q.addQueryItem(QStringLiteral("bit"), QString::number(std::clamp(bit, 0, word ? 15 : 7)));
        if (word)
            q.addQueryItem(QStringLiteral("size"), QStringLiteral("2"));
        if (exact)
            q.addQueryItem(QStringLiteral("exact"), QStringLiteral("true"));
    }
    else if (kind == QLatin1String("exec"))
    {
        if (addr.trimmed().isEmpty())
        {
            if (error)
                *error = QStringLiteral("an address is needed");
            return fail();
        }
        if (!AddNumber(q, "addr", addr, error, "address") || !AddNumber(q, "addr_to", addrTo, error, "range end") ||
            !AddPage(q, page, error))
            return fail();
    }
    else if (kind == QLatin1String("port"))
    {
        q.addQueryItem(QStringLiteral("dir"), dir);
        if (port.trimmed().isEmpty())
        {
            if (error)
                *error = QStringLiteral("a port is needed");
            return fail();
        }
        if (!AddNumber(q, "port", port, error, "port") || !AddNumber(q, "port_mask", portMask, error, "port mask") ||
            !AddNumber(q, "value", value, error, "value"))
            return fail();
    }
    else if (kind == QLatin1String("border"))
    {
        if (!AddNumber(q, "value", value, error, "colour"))
            return fail();
    }
    else if (kind == QLatin1String("key"))
    {
        if (!key.trimmed().isEmpty())
            q.addQueryItem(QStringLiteral("key"), key.trimmed());
        if (!pressed)
            q.addQueryItem(QStringLiteral("pressed"), QStringLiteral("false"));
    }
    else if (kind == QLatin1String("screen"))
    {
        q.addQueryItem(QStringLiteral("cond"), cond == QLatin1String("cleared") ? cond : QStringLiteral("change"));
        q.addQueryItem(QStringLiteral("min_changed"), QString::number(std::clamp(minChanged, 1, 100)));
    }
    else
    {
        if (error)
            *error = QStringLiteral("unknown kind %1").arg(kind);
        return fail();
    }
    return q;
}

QString FindQuery::Describe() const
{
    QString d = kind;
    if (kind == QLatin1String("mem"))
    {
        d += QLatin1Char(' ') + addr.trimmed() + PageText(page) + (word ? QStringLiteral(" word ") : QStringLiteral(" ")) +
             cond;
        if (cond == QLatin1String("equals") || cond == QLatin1String("becomes") || cond == QLatin1String("differs"))
            d += QLatin1Char(' ') + value.trimmed();
        if (cond == QLatin1String("bit_set") || cond == QLatin1String("bit_clear"))
            d += QLatin1Char(' ') + QString::number(bit);
        if (exact)
            d += QStringLiteral(" exact");
    }
    else if (kind == QLatin1String("exec"))
        d += QLatin1Char(' ') + addr.trimmed() +
             (addrTo.trimmed().isEmpty() ? QString() : QStringLiteral("..") + addrTo.trimmed()) + PageText(page);
    else if (kind == QLatin1String("port"))
    {
        d += QLatin1Char(' ') + dir + QLatin1Char(' ') + port.trimmed();
        if (!portMask.trimmed().isEmpty())
            d += QLatin1Char('/') + portMask.trimmed();
        if (!value.trimmed().isEmpty())
            d += QStringLiteral(" = ") + value.trimmed();
    }
    else if (kind == QLatin1String("border"))
        d += value.trimmed().isEmpty() ? QStringLiteral(" changed") : QStringLiteral(" = ") + value.trimmed();
    else if (kind == QLatin1String("key"))
        d += QLatin1Char(' ') + (key.trimmed().isEmpty() ? QStringLiteral("any") : key.trimmed()) +
             (pressed ? QStringLiteral(" pressed") : QStringLiteral(" released"));
    else if (kind == QLatin1String("screen"))
        d += cond == QLatin1String("cleared") ? QStringLiteral(" cleared")
                                              : QStringLiteral(" changed %1%").arg(minChanged);
    return d;
}

bool FindQuery::operator==(const FindQuery& o) const
{
    return Describe() == o.Describe();
}

QVector<FoundHit> ParseHits(const QJsonValue& body)
{
    QVector<FoundHit> hits;
    for (const QJsonValue& v : body.toObject().value("hits").toArray())
    {
        const QJsonObject o = v.toObject();
        FoundHit h;
        h.frame = o.value("frame").toInteger();
        h.tinframe = o.value("tinframe").toInteger();
        if (o.contains("pc"))
        {
            h.pc = o.value("pc").toInt(-1);
            const QJsonValue page = o.value("code_page");
            h.codePage = page.isString() ? page.toString() : QString::number(page.toInteger());
            h.text = o.value("text").toString();
        }
        if (o.contains("before"))
        {
            h.before = o.value("before").toInt(-1);
            h.after = o.value("after").toInt(-1);
        }
        h.device = o.value("device").toBool(false);
        h.why = o.value("why").toString();
        hits.append(h);
    }
    std::sort(hits.begin(), hits.end(), Before);
    return hits;
}

Finder::Finder(Session& session, Connection& connection, QObject* parent)
    : QObject(parent), _session(session), _connection(connection)
{
    connect(&_session, &Session::changed, this, &Finder::OnSessionChanged);
}

QString Finder::LineageKey() const
{
    const Position& pos = _session.GetPosition();
    if (!_session.Attached() || !pos.valid || !pos.history)
        return {};
    // Hits belong to a lineage: another attach, another branch, another history start. A recording that grows keeps them
    return QStringLiteral("%1/%2/%3").arg(_session.Generation()).arg(pos.branchId).arg(pos.first);
}

bool Finder::WaitingForPause() const
{
    return _session.Recording() && _session.MachineRunning();
}

double Finder::Progress() const
{
    qint64 total = _last - _first + 1;
    if (_mode == Mode::Next)
        total = _last - _fromFrame + 1;
    else if (_mode == Mode::Previous)
        total = _fromFrame - _first + 1;
    if (total <= 0)
        return 1.0;
    return std::clamp(static_cast<double>(_covered) / static_cast<double>(total), 0.0, 1.0);
}

void Finder::Remember(const FindQuery& query)
{
    _history.erase(std::remove(_history.begin(), _history.end(), query), _history.end());
    _history.prepend(query);
    while (_history.size() > kHistory)
        _history.removeLast();
}

int Finder::FirstAfter(qint64 frame, qint64 tinframe) const
{
    for (int i = 0; i < _hits.size(); ++i)
        if (_hits[i].frame > frame || (_hits[i].frame == frame && _hits[i].tinframe > tinframe))
            return i;
    return -1;
}

int Finder::LastBefore(qint64 frame, qint64 tinframe) const
{
    for (int i = static_cast<int>(_hits.size()) - 1; i >= 0; --i)
        if (_hits[i].frame < frame || (_hits[i].frame == frame && _hits[i].tinframe < tinframe))
            return i;
    return -1;
}

void Finder::Find(const FindQuery& query, Mode mode)
{
    QString error;
    const QUrlQuery params = query.Params(&error);
    if (!error.isEmpty())
    {
        _status = error;
        emit changed();
        return;
    }
    qint64 first = 0;
    qint64 last = 0;
    const QString lineage = LineageKey();
    if (lineage.isEmpty() || !_session.PastFrames(first, last))
    {
        _status = QStringLiteral("no history to search");
        emit changed();
        return;
    }
    const bool sameSearch = _hasQuery && query == _query && lineage == _lineage;
    if (!sameSearch)
    {
        _hits.clear();
        _selected = -1;
        _complete = false;
    }
    _query = query;
    _hasQuery = true;
    _params = params;
    _lineage = lineage;
    Remember(query);

    // From the playhead; standing on the selected hit (a seek lands on its instruction's boundary), from the hit
    const Position& pos = _session.GetPosition();
    _fromFrame = std::clamp(_session.TargetFrame(), first, last);
    _fromTin = _session.TargetFrame() == pos.frame ? pos.tinframe : 0;
    if (_selected >= 0 && _hits[_selected].frame == _fromFrame)
        _fromTin = _hits[_selected].tinframe;
    _first = first;
    _last = last;
    _mode = mode;

    // Every hit already known (a whole walk done): Next and Previous need no call
    if (_complete && mode != Mode::All)
    {
        const int index = mode == Mode::Next ? FirstAfter(_fromFrame, _fromTin) : LastBefore(_fromFrame, _fromTin);
        _active = false;
        if (index >= 0)
        {
            Select(index);
            _status = QStringLiteral("hit %1 of %2").arg(index + 1).arg(_hits.size());
        }
        else
            _status = mode == Mode::Next ? QStringLiteral("no hit after the playhead")
                                         : QStringLiteral("no hit before the playhead");
        emit changed();
        return;
    }

    _next = _fromFrame;
    _wrapped = false;
    _covered = 0;
    _stopAfter = false;
    _active = true;
    ++_generation;
    _status = WaitingForPause() ? QStringLiteral("pause to search") : QStringLiteral("searching");
    emit changed();
    Pump();
}

void Finder::Stop()
{
    if (!_active)
        return;
    if (!_inFlight)
    {
        Finish(QStringLiteral("stopped, %1 hits").arg(_hits.size()));
        return;
    }
    _stopAfter = true;
    _status = QStringLiteral("stopping after this window");
    emit changed();
}

void Finder::Clear()
{
    ++_generation;
    _active = false;
    _stopAfter = false;
    _hits.clear();
    _selected = -1;
    _hasQuery = false;
    _complete = false;
    _status.clear();
    emit changed();
}

void Finder::Select(int index)
{
    if (index < 0 || index >= _hits.size())
        return;
    _selected = index;
    _session.SeekExact(_hits[index].frame, _hits[index].tinframe);
    emit changed();
}

void Finder::Finish(const QString& status)
{
    _active = false;
    _stopAfter = false;
    _status = status;
    emit changed();
}

void Finder::Merge(const QVector<FoundHit>& hits)
{
    const FoundHit selected = _selected >= 0 ? _hits[_selected] : FoundHit{};
    const bool hadSelected = _selected >= 0;
    for (const FoundHit& h : hits)
    {
        const auto at = std::lower_bound(_hits.begin(), _hits.end(), h, Before);
        if (at != _hits.end() && at->SameMoment(h))
            continue;
        _hits.insert(at, h);
    }
    _selected = -1;
    if (hadSelected)
        for (int i = 0; i < _hits.size(); ++i)
            if (_hits[i].SameMoment(selected))
                _selected = i;
}

void Finder::OnSessionChanged(unsigned changes)
{
    Q_UNUSED(changes);
    const QString lineage = LineageKey();
    if (!_lineage.isEmpty() && lineage != _lineage && (!_hits.isEmpty() || _active))
    {
        // Another lineage: its hits are not these. The query stays for the next search
        ++_generation;
        _active = false;
        _hits.clear();
        _selected = -1;
        _complete = false;
        _lineage = lineage;
        _status = lineage.isEmpty() ? QString() : QStringLiteral("another branch: search again");
        emit changed();
        return;
    }
    if (_active && !_inFlight)
        Pump();  // a pause the search waited for
}

void Finder::Pump()
{
    if (!_active || _inFlight)
        return;
    if (WaitingForPause())
    {
        if (_status != QLatin1String("pause to search"))
        {
            _status = QStringLiteral("pause to search");
            emit changed();
        }
        return;
    }
    qint64 from = 0;
    qint64 to = 0;
    if (_mode == Mode::Previous)
    {
        to = _next;
        from = std::max(_first, _next - kWindowFrames + 1);
    }
    else
    {
        from = _next;
        const qint64 end = _wrapped ? _fromFrame - 1 : _last;
        to = std::min(end, _next + kWindowFrames - 1);
    }
    QUrlQuery q = _params;
    q.addQueryItem(QStringLiteral("order"), _mode == Mode::Previous ? QStringLiteral("last") : QStringLiteral("first"));
    q.addQueryItem(QStringLiteral("from_frame"), QString::number(from));
    q.addQueryItem(QStringLiteral("to_frame"), QString::number(to));
    q.addQueryItem(QStringLiteral("limit"), QString::number(kLimit));
    _inFlight = true;
    ++_requests;
    _status = QStringLiteral("searching %1..%2").arg(from).arg(to);
    emit changed();
    const quint64 generation = _generation;
    const quint64 attach = _session.Generation();
    _connection.Call(QStringLiteral("GET"), _session.Route(QStringLiteral("ttd/find-event?") + q.toString(QUrl::FullyEncoded)),
                     QJsonValue(), [this, generation, attach, from, to](int status, const QJsonValue& body) {
                         _inFlight = false;
                         if (generation != _generation || attach != _session.Generation())
                         {
                             Pump();  // a newer walk waited for this call to come back
                             return;
                         }
                         OnWindow(status, body, from, to);
                     });
}

void Finder::OnWindow(int status, const QJsonValue& body, qint64 from, qint64 to)
{
    if (!Ok(status))
    {
        Finish(ReplyError(status, body));
        return;
    }
    const QJsonObject o = body.toObject();
    Merge(ParseHits(body));
    const bool more = o.value("more").toBool(false);
    const QString barrier = o.value("barriers").toArray().isEmpty() ? QString()
                                                                   : o.value("barriers").toArray().first().toString();

    if (_mode == Mode::Previous)
    {
        const qint64 nextTo = more ? o.value("next_to_frame").toInteger(from - 1) : from - 1;
        _covered += to - std::max(from, nextTo + 1) + 1;
        const int index = LastBefore(_fromFrame, _fromTin);
        if (index >= 0)
        {
            Select(index);
            Finish(QStringLiteral("hit at %1:%2").arg(_hits[index].frame).arg(_hits[index].tinframe));
            return;
        }
        _next = nextTo;
        if (_next < _first)
        {
            Finish(QStringLiteral("no hit before the playhead"));
            return;
        }
    }
    else
    {
        const qint64 nextFrom = more ? o.value("next_from_frame").toInteger(to + 1) : to + 1;
        _covered += std::min(to, nextFrom - 1) - from + 1;
        if (_mode == Mode::Next)
        {
            const int index = FirstAfter(_fromFrame, _fromTin);
            if (index >= 0)
            {
                Select(index);
                Finish(QStringLiteral("hit at %1:%2").arg(_hits[index].frame).arg(_hits[index].tinframe));
                return;
            }
        }
        _next = nextFrom;
        const qint64 end = _wrapped ? _fromFrame - 1 : _last;
        if (_next > end)
        {
            if (_mode == Mode::All && !_wrapped && _fromFrame > _first)
            {
                _wrapped = true;
                _next = _first;
            }
            else
            {
                if (_mode == Mode::All)
                {
                    _complete = true;
                    if (_selected < 0 && !_hits.isEmpty())
                    {
                        const int after = FirstAfter(_fromFrame, _fromTin);
                        _selected = after >= 0 ? after : 0;
                    }
                }
                Finish(_mode == Mode::All ? QStringLiteral("%1 hits").arg(_hits.size())
                                          : QStringLiteral("no hit after the playhead"));
                return;
            }
        }
    }
    if (_stopAfter)
    {
        Finish(QStringLiteral("stopped, %1 hits").arg(_hits.size()));
        return;
    }
    if (!barrier.isEmpty() && _hits.isEmpty())
        _status = QStringLiteral("searching (past a barrier: %1)").arg(barrier);
    Pump();
}

}  // namespace studio
