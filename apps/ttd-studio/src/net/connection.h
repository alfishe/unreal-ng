// The studio's link to one emulator process: calls (any WebAPI route, answered asynchronously) and state topics.
// Connection is the interface the model sees (tests drive it with a fake); StudioConnection is the real one, over the
// WebSocket of /api/v1/ws: `call` / `result` with request ids, `subscribe` / `state` / `gone`
// (docs/emulator/design/control-interfaces/websocket-interface.md §2, §3).
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

namespace studio
{

class WsClient;

/// A call's answer: the HTTP status (0 when the connection could not carry it) and the JSON body
using Reply = std::function<void(int status, const QJsonValue& body)>;

class Connection : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    /// method GET / POST / PATCH / DELETE / PUT; path a WebAPI route with its query; body any JSON (Null: none).
    /// The reply always comes, later, on this thread (status 0 when the connection is down or drops)
    virtual void Call(const QString& method, const QString& path, const QJsonValue& body, Reply reply) = 0;
    /// Adds topics; kept and sent again after every reconnect
    virtual void Subscribe(const QStringList& topics, int maxHz) = 0;
    [[nodiscard]] virtual bool IsOpen() const = 0;

signals:
    void openChanged(bool open);
    /// A state topic's value for an instance ("" for a topic of the process)
    void topicState(const QString& topic, const QString& instance, const QJsonValue& value);
    void instanceGone(const QString& instance);
};

class StudioConnection : public Connection
{
    Q_OBJECT

public:
    explicit StudioConnection(QObject* parent = nullptr);
    ~StudioConnection() override;

    /// ws://host:port/api/v1/ws
    bool Start(const QString& url);
    void Stop();
    [[nodiscard]] QString Url() const;
    [[nodiscard]] QString LastError() const
    {
        return _lastError;
    }
    /// The last call's round trip in ms (-1 before the first answer)
    [[nodiscard]] int LastRoundTripMs() const
    {
        return _roundTripMs;
    }

    void Call(const QString& method, const QString& path, const QJsonValue& body, Reply reply) override;
    void Subscribe(const QStringList& topics, int maxHz) override;
    [[nodiscard]] bool IsOpen() const override;

private:
    struct Pending
    {
        Reply reply;
        QElapsedTimer sent;
    };

    void OnOpened();
    void OnText(const QByteArray& text);
    void OnClosed(int code, const QString& reason);
    void FailAll();
    void SendSubscribe();

    WsClient* _ws = nullptr;
    qint64 _nextRid = 1;
    QHash<qint64, Pending> _pending;
    QStringList _topics;
    int _maxHz = 30;
    QString _lastError;
    int _roundTripMs = -1;
    bool _open = false;
};

}  // namespace studio
