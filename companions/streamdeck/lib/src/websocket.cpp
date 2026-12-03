#include "sdb/websocket.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <random>

namespace sdb::ws
{
namespace
{

constexpr std::size_t kMaxHandshake = 16 * 1024;

}  // namespace

using unreal::ws::ContainsTokenNoCase;
using unreal::ws::EqualsNoCase;
using unreal::ws::HeaderValue;

Client::Client(net::EventLoop& loop, ClientOptions options)
    : _loop(loop), _options(std::move(options)), _rng(std::random_device{}())
{
    ParseUrl(_options.url, &_url, &_urlError);
}

Client::~Client()
{
    CancelTimers();
    if (_pinger)
        _loop.Cancel(_pinger);
    if (_socket != net::kInvalidSocket)
    {
        _loop.Unwatch(_socket);
        net::CloseSocket(_socket);
    }
}

void Client::Start()
{
    if (_state != State::Idle && _state != State::Stopped)
        return;
    _backoff = std::chrono::milliseconds(0);
    if (_options.pingInterval.count() > 0 && !_pinger)
    {
        _pinger = _loop.Every(_options.pingInterval, [this] {
            if (_state != State::Open)
                return;
            if (net::EventLoop::Clock::now() - _lastRx > _options.idleTimeout)
            {
                Drop(kCloseAbnormal, "no traffic from the server");
                return;
            }
            Queue(Opcode::Ping, {});
        });
    }
    Connect();
}

void Client::Close(int code, std::string_view reason)
{
    const State was = _state;
    _options.reconnect = false;
    if (was == State::Open)
    {
        SendClose(code, reason);
        return;
    }
    if (was == State::Closing || was == State::Stopped)
        return;
    CancelTimers();
    if (_socket != net::kInvalidSocket)
        Drop(kCloseAbnormal, "closed before the connection opened");
    _state = State::Stopped;
}

bool Client::SendText(std::string_view text)
{
    if (_state != State::Open || Buffered() > _options.highWater)
        return false;
    Queue(Opcode::Text, text);
    return true;
}

bool Client::SendBinary(std::string_view bytes)
{
    if (_state != State::Open || Buffered() > _options.highWater)
        return false;
    Queue(Opcode::Binary, bytes);
    return true;
}

void Client::Connect()
{
    if (!_urlError.empty())
    {
        _state = State::Stopped;
        if (onClose)
            onClose(kCloseAbnormal, _urlError);
        return;
    }
    _state = State::Connecting;
    _in.clear();
    _out.clear();
    _outSent = 0;
    _message.clear();
    _inMessage = false;
    _tcpConnected = false;
    _upgraded = false;

    std::string error;
    _socket = net::ConnectStart(_url.host, _url.port, &error);
    if (_socket == net::kInvalidSocket)
    {
        Drop(kCloseAbnormal, error);
        return;
    }
    _loop.Watch(_socket, false, true, [this](bool r, bool w, bool e) { OnIo(r, w, e); });
    _deadline = _loop.After(_options.connectTimeout, [this] {
        _deadline = 0;
        Drop(kCloseAbnormal, "connect timed out");
    });
}

void Client::OnIo(bool readable, bool writable, bool error)
{
    if (!_tcpConnected)
    {
        if (!writable && !error)
            return;
        if (const int e = net::SocketError(_socket); e != 0 || error)
        {
            Drop(kCloseAbnormal, "connect " + _url.host + ":" + std::to_string(_url.port) + " failed");
            return;
        }
        OnConnected();
        return;
    }
    if (readable || error)
    {
        char buf[16384];
        bool gone = false;
        for (;;)
        {
            const long n = net::Recv(_socket, buf, sizeof buf);
            if (n == 0)
                break;
            if (n < 0)
            {
                gone = true;
                break;
            }
            _in.append(buf, static_cast<std::size_t>(n));
            _lastRx = net::EventLoop::Clock::now();
        }
        // What arrived before the end is handled first: a close frame then reports its own code.
        if (_upgraded || ReadHandshake())
            ReadFrames();
        if (_socket == net::kInvalidSocket)
            return;
        if (gone)
        {
            // After our close frame the end of the stream is the answer: some servers (Drogon) close the TCP
            // connection instead of echoing the frame.
            if (_state == State::Closing)
                Drop(_closeCode, _closeReason);
            else
                Drop(kCloseAbnormal, "connection lost");
            return;
        }
    }
    if (writable)
        Flush();
}

void Client::OnConnected()
{
    _tcpConnected = true;
    std::string nonce(16, '\0');
    for (auto& c : nonce)
        c = static_cast<char>(NextRandomByte());
    _key = Base64(nonce);
    const bool v6 = _url.host.find(':') != std::string::npos;
    std::string host = v6 ? "[" + _url.host + "]" : _url.host;
    if (_url.port != 80)
        host += ":" + std::to_string(_url.port);
    std::string req = "GET " + _url.path + " HTTP/1.1\r\nHost: " + host +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + _key +
                      "\r\nSec-WebSocket-Version: 13\r\n";
    for (const auto& [k, v] : _options.headers)
        req += k + ": " + v + "\r\n";
    req += "\r\n";
    _out += req;
    Flush();
}

bool Client::ReadHandshake()
{
    const std::size_t end = _in.find("\r\n\r\n");
    if (end == std::string::npos)
    {
        if (_in.size() > kMaxHandshake)
            Drop(kCloseAbnormal, "upgrade answer too long");
        return false;
    }
    const std::string head = _in.substr(0, end);
    _in.erase(0, end + 4);
    const std::size_t sp = head.find(' ');
    const int status = sp == std::string::npos ? 0 : std::atoi(head.c_str() + sp + 1);
    if (status != 101)
    {
        const std::size_t eol = head.find("\r\n");
        Drop(kCloseAbnormal,
             "upgrade refused: " + head.substr(sp == std::string::npos ? 0 : sp + 1,
                                               eol == std::string::npos ? std::string::npos : eol - sp - 1));
        return false;
    }
    if (!EqualsNoCase(HeaderValue(head, "Upgrade"), "websocket") ||
        !ContainsTokenNoCase(HeaderValue(head, "Connection"), "upgrade") ||
        HeaderValue(head, "Sec-WebSocket-Accept") != AcceptKey(_key))
    {
        Drop(kCloseAbnormal, "bad upgrade answer");
        return false;
    }
    _upgraded = true;
    if (_deadline)
    {
        _loop.Cancel(_deadline);
        _deadline = 0;
    }
    _state = State::Open;
    _backoff = std::chrono::milliseconds(0);
    _lastRx = net::EventLoop::Clock::now();
    ++_connections;
    UpdateInterest();
    if (onOpen)
        onOpen();
    return _socket != net::kInvalidSocket;
}

void Client::ReadFrames()
{
    while (_socket != net::kInvalidSocket && _upgraded)
    {
        Frame frame;
        int code = 0;
        const DecodeResult r = DecodeFrame(_in, frame, _options.maxMessage, &code);
        if (r == DecodeResult::NeedMore)
            return;
        if (r == DecodeResult::Error)
        {
            SendClose(code, code == kCloseTooBig ? "message too big" : "protocol error");
            _in.clear();
            return;
        }
        if (frame.masked)
        {
            SendClose(kCloseProtocolError, "masked frame from the server");
            _in.clear();
            return;
        }
        HandleFrame(frame);
    }
}

void Client::HandleFrame(Frame& frame)
{
    switch (frame.op)
    {
        case Opcode::Ping:
            if (_state == State::Open)
                Queue(Opcode::Pong, frame.payload);
            return;
        case Opcode::Pong:
            return;
        case Opcode::Close: {
            int code = kCloseNoStatus;
            std::string reason;
            if (frame.payload.size() >= 2)
            {
                code = (static_cast<std::uint8_t>(frame.payload[0]) << 8) | static_cast<std::uint8_t>(frame.payload[1]);
                reason = frame.payload.substr(2);
            }
            if (_state == State::Open)
                Queue(Opcode::Close, frame.payload.substr(0, 2));  // echo the code
            Flush();
            Drop(code, reason);
            return;
        }
        case Opcode::Text:
        case Opcode::Binary:
            if (_inMessage)
            {
                SendClose(kCloseProtocolError, "new message inside a fragmented one");
                return;
            }
            if (frame.fin)
            {
                if (_state != State::Open)
                    return;
                if (frame.op == Opcode::Text && onText)
                    onText(frame.payload);
                else if (frame.op == Opcode::Binary && onBinary)
                    onBinary(frame.payload);
                return;
            }
            _inMessage = true;
            _messageOp = frame.op;
            _message = std::move(frame.payload);
            return;
        case Opcode::Continuation:
            if (!_inMessage)
            {
                SendClose(kCloseProtocolError, "continuation without a message");
                return;
            }
            if (_message.size() + frame.payload.size() > _options.maxMessage)
            {
                SendClose(kCloseTooBig, "message too big");
                return;
            }
            _message += frame.payload;
            if (!frame.fin)
                return;
            _inMessage = false;
            if (_state == State::Open)
            {
                const std::string message = std::move(_message);
                _message.clear();
                if (_messageOp == Opcode::Text && onText)
                    onText(message);
                else if (_messageOp == Opcode::Binary && onBinary)
                    onBinary(message);
            }
            return;
    }
}

std::uint8_t Client::NextRandomByte()
{
    _rng = _rng * 1664525u + 1013904223u;  // masks and the nonce need no secrecy (RFC 6455 §10.3: unpredictable)
    return static_cast<std::uint8_t>(_rng >> 24);
}

void Client::Queue(Opcode op, std::string_view payload)
{
    std::uint8_t mask[4];
    for (auto& b : mask)
        b = NextRandomByte();
    _out += EncodeFrame(op, payload, true, mask);
    Flush();
}

void Client::Flush()
{
    while (_socket != net::kInvalidSocket && _outSent < _out.size())
    {
        const long n = net::Send(_socket, _out.data() + _outSent, _out.size() - _outSent);
        if (n == 0)
            break;
        if (n < 0)
        {
            Drop(kCloseAbnormal, "connection lost");
            return;
        }
        _outSent += static_cast<std::size_t>(n);
    }
    if (_outSent == _out.size())
    {
        _out.clear();
        _outSent = 0;
    }
    else if (_outSent > (64u << 10))
    {
        _out.erase(0, _outSent);
        _outSent = 0;
    }
    UpdateInterest();
}

void Client::UpdateInterest()
{
    if (_socket != net::kInvalidSocket && _tcpConnected)
        _loop.Modify(_socket, true, Buffered() > 0);
}

void Client::SendClose(int code, std::string_view reason)
{
    if (_state != State::Open)
        return;
    std::string payload;
    payload += static_cast<char>((code >> 8) & 0xFF);
    payload += static_cast<char>(code & 0xFF);
    payload += reason.substr(0, 123);
    Queue(Opcode::Close, payload);
    if (_socket == net::kInvalidSocket)
        return;
    _state = State::Closing;
    _closeCode = code;
    _closeReason = std::string(reason);
    CancelTimers();
    _deadline = _loop.After(_options.closeTimeout, [this, code, r = std::string(reason)] {
        _deadline = 0;
        Drop(code, r);
    });
}

void Client::Drop(int code, std::string_view reason)
{
    CancelTimers();
    if (_socket != net::kInvalidSocket)
    {
        _loop.Unwatch(_socket);
        net::CloseSocket(_socket);
        _socket = net::kInvalidSocket;
    }
    _upgraded = false;
    _tcpConnected = false;
    _inMessage = false;
    _message.clear();
    _out.clear();
    _outSent = 0;
    _state = _options.reconnect ? State::Waiting : State::Stopped;
    const std::string why(reason);
    if (onClose)
        onClose(code, why);
    if (_state == State::Waiting)
        ScheduleReconnect();
}

void Client::ScheduleReconnect()
{
    _backoff = _backoff.count() == 0 ? _options.reconnectMin : std::min(_backoff * 2, _options.reconnectMax);
    _deadline = _loop.After(_backoff, [this] {
        _deadline = 0;
        if (_state == State::Waiting)
            Connect();
    });
}

void Client::CancelTimers()
{
    if (_deadline)
    {
        _loop.Cancel(_deadline);
        _deadline = 0;
    }
}

}  // namespace sdb::ws
