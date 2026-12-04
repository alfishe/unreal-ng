#include "net/connection.h"

#include "net/wsclient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

namespace studio
{

StudioConnection::StudioConnection(QObject* parent) : Connection(parent), _ws(new WsClient(this))
{
    connect(_ws, &WsClient::opened, this, &StudioConnection::OnOpened);
    connect(_ws, &WsClient::textReceived, this, &StudioConnection::OnText);
    connect(_ws, &WsClient::closed, this, &StudioConnection::OnClosed);
}

StudioConnection::~StudioConnection()
{
    // Pending replies are dropped unanswered: their owners go with the window
    _pending.clear();
}

bool StudioConnection::Start(const QString& url)
{
    if (!_ws->Start(url))
    {
        _lastError = _ws->Error();
        return false;
    }
    return true;
}

void StudioConnection::Stop()
{
    _ws->Stop();
    FailAll();
    if (_open)
    {
        _open = false;
        emit openChanged(false);
    }
}

QString StudioConnection::Url() const
{
    return _ws->Url();
}

bool StudioConnection::IsOpen() const
{
    return _ws->IsOpen();
}

void StudioConnection::Call(const QString& method, const QString& path, const QJsonValue& body, Reply reply)
{
    if (!_ws->IsOpen())
    {
        QTimer::singleShot(0, this, [reply] {
            if (reply)
                reply(0, QJsonValue());
        });
        return;
    }
    const qint64 rid = _nextRid++;
    QJsonObject message{{"op", "call"}, {"rid", rid}, {"method", method}, {"path", path}};
    if (!body.isNull() && !body.isUndefined())
        message["body"] = body;
    Pending pending{std::move(reply), {}};
    pending.sent.start();
    _pending.insert(rid, std::move(pending));
    _ws->SendText(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

void StudioConnection::Subscribe(const QStringList& topics, int maxHz)
{
    for (const QString& topic : topics)
        if (!_topics.contains(topic))
            _topics.append(topic);
    _maxHz = maxHz;
    if (_ws->IsOpen())
        SendSubscribe();
}

void StudioConnection::SendSubscribe()
{
    if (_topics.isEmpty())
        return;
    const QJsonObject message{{"op", "subscribe"}, {"topics", QJsonArray::fromStringList(_topics)}, {"max_hz", _maxHz}};
    _ws->SendText(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

void StudioConnection::OnOpened()
{
    _lastError.clear();
    _open = true;
    SendSubscribe();
    emit openChanged(true);
}

void StudioConnection::OnText(const QByteArray& text)
{
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(text, &error);
    if (!doc.isObject())
        return;
    const QJsonObject message = doc.object();
    const QString op = message.value("op").toString();
    if (op == QLatin1String("state"))
    {
        emit topicState(message.value("t").toString(), message.value("instance").toString(), message.value("value"));
        return;
    }
    if (op == QLatin1String("gone"))
    {
        emit instanceGone(message.value("instance").toString());
        return;
    }
    if (op == QLatin1String("result") || (op == QLatin1String("error") && message.contains("rid")))
    {
        const qint64 rid = message.value("rid").toInteger(-1);
        auto it = _pending.find(rid);
        if (it == _pending.end())
            return;
        Pending pending = std::move(it.value());
        _pending.erase(it);
        _roundTripMs = static_cast<int>(pending.sent.elapsed());
        if (!pending.reply)
            return;
        if (op == QLatin1String("result"))
            pending.reply(message.value("status").toInt(), message.value("body"));
        else  // the socket's own refusal (busy, bad_request): no HTTP status, the error as the body
            pending.reply(503, message);
        return;
    }
    if (op == QLatin1String("error"))
        _lastError = message.value("error").toString() + QStringLiteral(": ") + message.value("message").toString();
}

void StudioConnection::OnClosed(int code, const QString& reason)
{
    _lastError = QStringLiteral("%1 (%2)").arg(reason).arg(code);
    FailAll();
    if (_open)
    {
        _open = false;
        emit openChanged(false);
    }
}

void StudioConnection::FailAll()
{
    QHash<qint64, Pending> pending;
    pending.swap(_pending);
    for (auto it = pending.begin(); it != pending.end(); ++it)
        if (it->reply)
            it->reply(0, QJsonValue());
}

}  // namespace studio
