#include "net/wsclient.h"

#include <algorithm>

namespace studio
{
namespace
{
constexpr std::size_t kMaxHandshake = 16 * 1024;
}  // namespace

using unreal::ws::DecodeResult;
using unreal::ws::Frame;
using unreal::ws::Opcode;

WsClient::WsClient(QObject* parent) : WsClient(Options{}, parent)
{
}

WsClient::WsClient(Options options, QObject* parent)
    : QObject(parent), _options(options), _rng(std::random_device{}())
{
    _deadline.setSingleShot(true);
    _retry.setSingleShot(true);
    connect(&_deadline, &QTimer::timeout, this, [this] { Drop(unreal::ws::kCloseAbnormal, "connect timed out"); });
    connect(&_retry, &QTimer::timeout, this, &WsClient::Connect);
    connect(&_pinger, &QTimer::timeout, this, &WsClient::OnPing);
    connect(&_socket, &QTcpSocket::connected, this, &WsClient::OnConnected);
    connect(&_socket, &QTcpSocket::readyRead, this, &WsClient::OnReadyRead);
    connect(&_socket, &QTcpSocket::disconnected, this,
            [this] { Drop(unreal::ws::kCloseAbnormal, "the connection was closed"); });
    connect(&_socket, &QTcpSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) { Drop(unreal::ws::kCloseAbnormal, _socket.errorString()); });
}

WsClient::~WsClient()
{
    _state = State::Stopped;
    _socket.disconnect(this);
    _socket.abort();
}

bool WsClient::Start(const QString& url)
{
    std::string error;
    const QByteArray bytes = url.toUtf8();
    if (!unreal::ws::ParseUrl(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), &_url,
                              &error))
    {
        _error = QString::fromStdString(error);
        return false;
    }
    _urlText = url;
    _error.clear();
    _backoffMs = 0;
    _retry.stop();
    Connect();
    return true;
}

void WsClient::Stop()
{
    _retry.stop();
    _deadline.stop();
    _pinger.stop();
    if (_state == State::Open)
    {
        std::string payload;
        payload.push_back(static_cast<char>((unreal::ws::kCloseNormal >> 8) & 0xFF));
        payload.push_back(static_cast<char>(unreal::ws::kCloseNormal & 0xFF));
        SendFrame(Opcode::Close, payload);
        _socket.flush();
    }
    _state = State::Stopped;
    _socket.abort();
}

bool WsClient::SendText(const QByteArray& text)
{
    if (_state != State::Open)
        return false;
    SendFrame(Opcode::Text, std::string_view(text.constData(), static_cast<std::size_t>(text.size())));
    return true;
}

void WsClient::Connect()
{
    _dropping = true;  // aborting a previous socket is not a drop of this attempt
    _socket.abort();
    _dropping = false;
    _state = State::Connecting;
    _upgraded = false;
    _in.clear();
    _message.clear();
    _inMessage = false;
    _deadline.start(_options.connectTimeoutMs);
    _socket.connectToHost(QString::fromStdString(_url.host), static_cast<quint16>(_url.port));
}

void WsClient::OnConnected()
{
    std::string raw(16, '\0');
    for (char& c : raw)
        c = static_cast<char>(NextRandomByte());
    _key = unreal::ws::Base64(raw);
    std::string request = "GET " + _url.path + " HTTP/1.1\r\n";
    request += "Host: " + _url.host + ":" + std::to_string(_url.port) + "\r\n";
    request += "Upgrade: websocket\r\nConnection: Upgrade\r\n";
    request += "Sec-WebSocket-Key: " + _key + "\r\nSec-WebSocket-Version: 13\r\n";
    // The studio is the GUI's human, as the debuggers: its changes open no automation session, the emulator's window
    // stays unlocked and shows no remote-control banner (an agent's explicit session still refuses them)
    request += "X-Unreal-Source: debugger\r\n";
    request += "User-Agent: unreal-ttd-studio\r\n\r\n";
    _socket.write(request.data(), static_cast<qint64>(request.size()));
}

void WsClient::OnReadyRead()
{
    const QByteArray chunk = _socket.readAll();
    _in.append(chunk.constData(), static_cast<std::size_t>(chunk.size()));
    _lastRx.restart();
    if (!_upgraded && !ReadHandshake())
        return;
    if (_upgraded)
        ReadFrames();
}

bool WsClient::ReadHandshake()
{
    const std::size_t end = _in.find("\r\n\r\n");
    if (end == std::string::npos)
    {
        if (_in.size() > kMaxHandshake)
            Drop(unreal::ws::kCloseAbnormal, "the upgrade answer is too long");
        return false;
    }
    const std::string head = _in.substr(0, end + 2);
    _in.erase(0, end + 4);
    const bool switching = head.rfind("HTTP/1.1 101", 0) == 0;
    if (!switching || !unreal::ws::EqualsNoCase(unreal::ws::HeaderValue(head, "Upgrade"), "websocket") ||
        !unreal::ws::ContainsTokenNoCase(unreal::ws::HeaderValue(head, "Connection"), "upgrade") ||
        unreal::ws::HeaderValue(head, "Sec-WebSocket-Accept") != unreal::ws::AcceptKey(_key))
    {
        const std::string status = head.substr(0, head.find("\r\n"));
        Drop(unreal::ws::kCloseAbnormal, QStringLiteral("the upgrade was refused: %1").arg(QString::fromStdString(status)));
        return false;
    }
    _upgraded = true;
    _deadline.stop();
    _state = State::Open;
    _backoffMs = 0;
    _connections++;
    _lastRx.restart();
    if (_options.pingIntervalMs > 0)
        _pinger.start(std::min(_options.pingIntervalMs, std::max(_options.idleTimeoutMs / 2, 1)));
    emit opened();
    return true;
}

void WsClient::ReadFrames()
{
    while (_state == State::Open)
    {
        Frame frame;
        int closeCode = unreal::ws::kCloseProtocolError;
        const DecodeResult result = unreal::ws::DecodeFrame(_in, frame, _options.maxMessage, &closeCode);
        if (result == DecodeResult::NeedMore)
            return;
        if (result == DecodeResult::Error)
        {
            Drop(closeCode, "a bad frame from the server");
            return;
        }
        HandleFrame(frame);
    }
}

void WsClient::HandleFrame(Frame& frame)
{
    switch (frame.op)
    {
        case Opcode::Ping:
            SendFrame(Opcode::Pong, frame.payload);
            return;
        case Opcode::Pong:
            return;
        case Opcode::Close:
        {
            int code = unreal::ws::kCloseNoStatus;
            if (frame.payload.size() >= 2)
                code = (static_cast<unsigned char>(frame.payload[0]) << 8) | static_cast<unsigned char>(frame.payload[1]);
            SendFrame(Opcode::Close, frame.payload.substr(0, 2));
            _socket.flush();
            Drop(code, QString::fromStdString(frame.payload.size() > 2 ? frame.payload.substr(2) : std::string()));
            return;
        }
        case Opcode::Text:
        case Opcode::Binary:
            if (_inMessage)
            {
                Drop(unreal::ws::kCloseProtocolError, "a new message inside a fragmented one");
                return;
            }
            if (!frame.fin)
            {
                _inMessage = true;
                _messageOp = frame.op;
                _message = std::move(frame.payload);
                return;
            }
            if (frame.op == Opcode::Text)
                emit textReceived(QByteArray(frame.payload.data(), static_cast<qsizetype>(frame.payload.size())));
            return;
        case Opcode::Continuation:
            if (!_inMessage)
            {
                Drop(unreal::ws::kCloseProtocolError, "a continuation without a message");
                return;
            }
            if (_message.size() + frame.payload.size() > _options.maxMessage)
            {
                Drop(unreal::ws::kCloseTooBig, "the message is too big");
                return;
            }
            _message += frame.payload;
            if (frame.fin)
            {
                _inMessage = false;
                if (_messageOp == Opcode::Text)
                    emit textReceived(QByteArray(_message.data(), static_cast<qsizetype>(_message.size())));
                _message.clear();
            }
            return;
    }
}

void WsClient::SendFrame(Opcode op, std::string_view payload)
{
    std::uint8_t mask[4];
    for (std::uint8_t& b : mask)
        b = NextRandomByte();
    const std::string bytes = unreal::ws::EncodeFrame(op, payload, true, mask);
    _socket.write(bytes.data(), static_cast<qint64>(bytes.size()));
}

void WsClient::Drop(int code, const QString& reason)
{
    if (_dropping || _state == State::Waiting || _state == State::Idle)
        return;
    _dropping = true;
    const bool stopped = _state == State::Stopped;
    _deadline.stop();
    _pinger.stop();
    _socket.abort();
    _upgraded = false;
    if (!stopped)
    {
        _state = State::Waiting;
        _backoffMs = _backoffMs == 0 ? _options.reconnectMinMs : std::min(_backoffMs * 2, _options.reconnectMaxMs);
        _retry.start(_backoffMs);
    }
    _dropping = false;
    if (!stopped)
        emit closed(code, reason);
}

void WsClient::OnPing()
{
    if (_state != State::Open)
        return;
    if (_lastRx.isValid() && _lastRx.elapsed() > _options.idleTimeoutMs)
    {
        Drop(unreal::ws::kCloseAbnormal, "the server went silent");
        return;
    }
    SendFrame(Opcode::Ping, {});
}

std::uint8_t WsClient::NextRandomByte()
{
    return static_cast<std::uint8_t>(_rng() & 0xFF);
}

}  // namespace studio
