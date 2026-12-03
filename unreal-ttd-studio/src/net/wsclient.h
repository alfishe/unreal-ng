// WebSocket client (RFC 6455) on Qt's event loop: TTD Studio's connection to unreal-ng's /api/v1/ws
// (docs/emulator/design/control-interfaces/websocket-interface.md). A QTcpSocket carries the bytes; the framing is
// shared with the Stream Deck daemon (shared/websocket, unreal::ws). Plain ws:// only, no extensions.
// Non-blocking, no thread of its own; it reconnects with backoff, pings and drops a silent connection.
#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTcpSocket>
#include <QTimer>

#include <cstdint>
#include <random>
#include <string>

#include "unreal/websocket/frame.h"

namespace studio
{

class WsClient : public QObject
{
    Q_OBJECT

public:
    enum class State
    {
        Idle,        // before Start()
        Connecting,  // TCP connect or the upgrade
        Open,
        Waiting,  // between attempts
        Stopped,  // Stop(): no more attempts
    };

    struct Options
    {
        int connectTimeoutMs = 3000;  // TCP connect plus the upgrade
        int pingIntervalMs = 15000;   // 0 = no pings
        int idleTimeoutMs = 30000;    // nothing received for this long: dropped
        int reconnectMinMs = 250;     // doubles after each failure up to reconnectMaxMs
        int reconnectMaxMs = 5000;
        std::size_t maxMessage = 32u << 20;  // a bigger incoming message closes with 1009
    };

    explicit WsClient(QObject* parent = nullptr);
    WsClient(Options options, QObject* parent);
    ~WsClient() override;

    /// ws://host[:port][/path]; false (and the reason in Error()) for anything else
    bool Start(const QString& url);
    /// Closes (a close frame when open) and stops reconnecting
    void Stop();
    /// false when not open
    bool SendText(const QByteArray& text);

    [[nodiscard]] State GetState() const
    {
        return _state;
    }
    [[nodiscard]] bool IsOpen() const
    {
        return _state == State::Open;
    }
    [[nodiscard]] QString Url() const
    {
        return _urlText;
    }
    [[nodiscard]] QString Error() const
    {
        return _error;
    }
    /// Successful upgrades so far
    [[nodiscard]] int Connections() const
    {
        return _connections;
    }

signals:
    void opened();
    void textReceived(const QByteArray& text);
    /// After every connection or attempt that ends: the close code (1006 without a close frame) and why
    void closed(int code, const QString& reason);

private:
    void Connect();
    void OnConnected();
    void OnReadyRead();
    bool ReadHandshake();
    void ReadFrames();
    void HandleFrame(unreal::ws::Frame& frame);
    void SendFrame(unreal::ws::Opcode op, std::string_view payload);
    void Drop(int code, const QString& reason);
    void OnPing();
    std::uint8_t NextRandomByte();

    Options _options;
    QTcpSocket _socket;
    QTimer _deadline;   // connect timeout
    QTimer _retry;      // the next attempt
    QTimer _pinger;     // pings and the idle check
    QElapsedTimer _lastRx;

    QString _urlText;
    unreal::ws::ParsedUrl _url;
    QString _error;
    State _state = State::Idle;
    bool _upgraded = false;
    bool _dropping = false;
    std::string _key;
    std::string _in;
    std::string _message;  // a fragmented message being assembled
    unreal::ws::Opcode _messageOp = unreal::ws::Opcode::Text;
    bool _inMessage = false;
    int _backoffMs = 0;
    int _connections = 0;
    std::mt19937 _rng;
};

}  // namespace studio
