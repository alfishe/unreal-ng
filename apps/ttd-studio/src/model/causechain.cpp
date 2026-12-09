#include "model/causechain.h"

#include "model/session.h"
#include "net/connection.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrlQuery>

#include <algorithm>
#include <functional>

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
}  // namespace

bool WhyTarget::FromInput(const QString& input, WhyTarget& target)
{
    const qsizetype eq = input.lastIndexOf(QLatin1Char('='));
    const QString name = (eq > 0 ? input.left(eq) : input).trimmed();
    if (name.isEmpty())
        return false;
    target = WhyTarget{};
    if (name.startsWith(QLatin1Char('(')))
    {
        // (#C003 RAM 0), (#0038 ROM), (#4000 VRAM 1)
        static const QRegularExpression memory(QStringLiteral(R"(^\(#([0-9A-Fa-f]{1,4})(?:\s+(\w+)(?:\s+(\d+))?)?\)$)"));
        const QRegularExpressionMatch m = memory.match(name);
        if (!m.hasMatch())
            return false;
        target.memory = true;
        target.addr = m.captured(1).toInt(nullptr, 16);
        if (m.captured(2) == QLatin1String("RAM") && !m.captured(3).isEmpty())
            target.physPage = m.captured(3).toInt();
        return true;
    }
    static const QRegularExpression reg(QStringLiteral(R"(^[A-Z]{1,3}'?$)"));
    if (!reg.match(name).hasMatch())
        return false;
    target.memory = false;
    target.reg = name;
    return true;
}

QString WhyTarget::Name() const
{
    if (!memory)
        return reg;
    const QString a = QStringLiteral("#%1").arg(addr, 4, 16, QLatin1Char('0')).toUpper();
    return physPage >= 0 ? QStringLiteral("(%1 RAM %2)").arg(a).arg(physPage) : QStringLiteral("(%1)").arg(a);
}

bool WhyLink::Address(int& address) const
{
    if (!name.startsWith(QLatin1String("(#")) || name.size() < 7)
        return false;
    bool ok = false;
    const int value = name.mid(2, 4).toInt(&ok, 16);
    if (!ok)
        return false;
    address = value;
    return true;
}

QVector<WhyLink> ParseLinks(const QJsonValue& body)
{
    QVector<WhyLink> links;
    for (const QJsonValue& v : body.toObject().value("links").toArray())
    {
        const QJsonObject o = v.toObject();
        WhyLink l;
        l.parent = o.value("parent").toInt(-1);
        l.depth = o.value("depth").toInt(0);
        l.kind = o.value("kind").toString();
        l.name = o.value("name").toString();
        l.value = o.value("value").toInt(0);
        if (o.contains("frame"))
        {
            l.hasMoment = true;
            l.frame = o.value("frame").toInteger();
            l.tinframe = o.value("tinframe").toInteger();
        }
        if (o.contains("pc"))
        {
            l.pc = o.value("pc").toInt(-1);
            const QJsonValue page = o.value("code_page");
            l.codePage = page.isString() ? page.toString() : QString::number(page.toInteger());
            l.text = o.value("text").toString();
        }
        for (const QJsonValue& in : o.value("inputs").toArray())
            l.inputs.append(in.toString());
        l.detail = o.value("detail").toString();
        l.stop = o.value("stop").toString();
        links.append(l);
    }
    return links;
}

CauseChain::CauseChain(Session& session, Connection& connection, QObject* parent)
    : QObject(parent), _session(session), _connection(connection)
{
    connect(&_session, &Session::changed, this, &CauseChain::OnSessionChanged);
}

QString CauseChain::LineageKey() const
{
    const Position& pos = _session.GetPosition();
    if (!_session.Attached() || !pos.valid || !pos.history)
        return {};
    return QStringLiteral("%1/%2/%3").arg(_session.Generation()).arg(pos.branchId).arg(pos.first);
}

bool CauseChain::WaitingForPause() const
{
    return _session.Recording() && _session.MachineRunning();
}

void CauseChain::Ask(const WhyTarget& target)
{
    ++_generation;
    _queue.clear();
    _links.clear();
    _selected = -1;
    _target = target;
    if (_target.frame < 0)
    {
        const Position& pos = _session.GetPosition();
        _target.frame = _session.TargetFrame();
        _target.tinframe = _target.frame == pos.frame ? pos.tinframe : 0;
    }
    _hasTarget = true;
    _lineage = LineageKey();
    if (_lineage.isEmpty())
    {
        _status = QStringLiteral("no history to ask");
        emit changed();
        return;
    }
    _queue.append({_target, -1});
    _status = QStringLiteral("asking why %1").arg(_target.Name());
    emit changed();
    Pump();
}

void CauseChain::AskAfterInstruction(const WhyTarget& target, qint64 frame, qint64 tinframe)
{
    Clear();
    _target = target;
    _target.frame = frame;
    _target.tinframe = tinframe;
    _hasTarget = true;
    _lineage = LineageKey();
    if (_lineage.isEmpty())
    {
        _status = QStringLiteral("no history to ask");
        emit changed();
        return;
    }
    _status = QStringLiteral("stepping the instruction at %1:%2").arg(frame).arg(tinframe);
    emit changed();
    const quint64 generation = _generation;
    const auto failed = [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation)
            return true;
        if (Ok(status))
            return false;
        _status = ReplyError(status, body);
        emit changed();
        return true;
    };
    _connection.Call(QStringLiteral("POST"), _session.Route(QStringLiteral("ttd/seek")),
                     QJsonObject{{"frame", frame}, {"tinframe", tinframe}},
                     [this, failed](int status, const QJsonValue& body) {
                         if (failed(status, body))
                             return;
                         _connection.Call(QStringLiteral("POST"), _session.Route(QStringLiteral("ttd/step-instruction")),
                                          QJsonObject{{"dir", "forward"}},
                                          [this, failed](int stepStatus, const QJsonValue& stepBody) {
                                              if (failed(stepStatus, stepBody))
                                                  return;
                                              WhyTarget after = _target;
                                              after.frame = stepBody.toObject().value("frame").toInteger(after.frame);
                                              after.tinframe =
                                                  stepBody.toObject().value("tinframe").toInteger(after.tinframe);
                                              Ask(after);
                                          });
                     });
}

void CauseChain::Follow(int link)
{
    if (link < 0 || link >= _links.size() || !_links[link].CanFollow())
        return;
    WhyLink& l = _links[link];
    l.followed = true;
    QStringList have;  // inputs already under it (a link cut by the link limit has some)
    for (const WhyLink& c : _links)
        if (c.parent == link)
            have.append(c.name);
    for (const QString& input : l.inputs)
    {
        WhyTarget t;
        if (!WhyTarget::FromInput(input, t))
            continue;
        const QString name = input.left(input.lastIndexOf(QLatin1Char('='))).trimmed();
        if (have.contains(name))
            continue;
        // The producer's start: its register inputs are what they were then, its memory inputs too (read by it)
        t.frame = l.frame;
        t.tinframe = l.tinframe;
        _queue.append({t, link});
    }
    _status = QStringLiteral("following %1").arg(l.name);
    emit changed();
    Pump();
}

void CauseChain::Clear()
{
    ++_generation;
    _queue.clear();
    _links.clear();
    _selected = -1;
    _hasTarget = false;
    _status.clear();
    emit changed();
}

void CauseChain::Select(int link)
{
    if (link < 0 || link >= _links.size())
        return;
    _selected = link;
    if (_links[link].hasMoment)
        _session.SeekExact(_links[link].frame, _links[link].tinframe);
    emit changed();
}

QVector<int> CauseChain::TreeOrder() const
{
    QVector<QVector<int>> children(_links.size());
    QVector<int> roots;
    for (int i = 0; i < _links.size(); ++i)
    {
        const int p = _links[i].parent;
        if (p >= 0 && p < i)
            children[p].append(i);
        else
            roots.append(i);
    }
    QVector<int> order;
    order.reserve(_links.size());
    std::function<void(int)> visit = [&](int i) {
        order.append(i);
        for (int c : children[i])
            visit(c);
    };
    for (int r : roots)
        visit(r);
    return order;
}

void CauseChain::OnSessionChanged(unsigned changes)
{
    Q_UNUSED(changes);
    const QString lineage = LineageKey();
    if (_hasTarget && !_lineage.isEmpty() && lineage != _lineage)
    {
        // Another lineage: the chain read this one's history
        Clear();
        _status = lineage.isEmpty() ? QString() : QStringLiteral("another branch: ask again");
        emit changed();
        return;
    }
    Pump();
}

void CauseChain::Pump()
{
    if (_inFlight || _queue.isEmpty())
        return;
    if (WaitingForPause())
    {
        if (_status != QLatin1String("pause to ask"))
        {
            _status = QStringLiteral("pause to ask");
            emit changed();
        }
        return;
    }
    const Job job = _queue.takeFirst();
    QUrlQuery q;
    if (job.target.memory)
    {
        q.addQueryItem(QStringLiteral("addr"), QString::number(job.target.addr));
        if (job.target.physPage >= 0)
            q.addQueryItem(QStringLiteral("phys_page"), QString::number(job.target.physPage));
    }
    else
        q.addQueryItem(QStringLiteral("reg"), job.target.reg);
    q.addQueryItem(QStringLiteral("frame"), QString::number(job.target.frame));
    q.addQueryItem(QStringLiteral("tinframe"), QString::number(job.target.tinframe));
    _inFlight = true;
    ++_requests;
    const quint64 generation = _generation;
    const quint64 attach = _session.Generation();
    _connection.Call(QStringLiteral("GET"), _session.Route(QStringLiteral("ttd/cause-chain?") + q.toString(QUrl::FullyEncoded)),
                     QJsonValue(), [this, job, generation, attach](int status, const QJsonValue& body) {
                         _inFlight = false;
                         if (generation != _generation || attach != _session.Generation())
                         {
                             Pump();
                             return;
                         }
                         OnAnswer(job, status, body);
                         Pump();
                     });
}

void CauseChain::OnAnswer(const Job& job, int status, const QJsonValue& body)
{
    if (!Ok(status))
    {
        _status = ReplyError(status, body);
        emit changed();
        return;
    }
    QVector<WhyLink> links = ParseLinks(body);
    const int base = static_cast<int>(_links.size());
    const int depthBase = job.graftUnder >= 0 ? _links[job.graftUnder].depth + 1 : 0;
    for (WhyLink& l : links)
    {
        l.parent = l.parent >= 0 ? l.parent + base : job.graftUnder;
        l.depth += depthBase;
        _links.append(l);
    }
    if (job.graftUnder < 0)
    {
        const int stops = static_cast<int>(std::count_if(_links.begin(), _links.end(),
                                                         [](const WhyLink& l) { return !l.stop.isEmpty(); }));
        _status = QStringLiteral("%1 links, %2 stopped, %3 frames traced")
                      .arg(_links.size())
                      .arg(stops)
                      .arg(body.toObject().value("frames_traced").toInteger());
    }
    else if (_queue.isEmpty())
        _status = QStringLiteral("%1 links").arg(_links.size());
    emit changed();
}

}  // namespace studio
