#include "net/connection.h"
#include "net/wsclient.h"
#include "unreal/websocket/frame.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace studio
{
namespace
{
/// A WebSocket server for one client at a time: answers the upgrade, then hands every text message to onText
class FakeWsServer : public QObject
{
public:
    FakeWsServer()
    {
        _server.listen(QHostAddress::LocalHost, 0);
        QObject::connect(&_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* socket = _server.nextPendingConnection())
            {
                _socket = socket;
                _buffer.clear();
                _upgraded = false;
                QObject::connect(socket, &QTcpSocket::readyRead, this, [this, socket] { OnRead(socket); });
            }
        });
    }
    [[nodiscard]] QString Url() const
    {
        return QStringLiteral("ws://127.0.0.1:%1/api/v1/ws").arg(_server.serverPort());
    }
    void SendText(const std::string& text)
    {
        if (_socket != nullptr)
            _socket->write(QByteArray::fromStdString(unreal::ws::EncodeFrame(unreal::ws::Opcode::Text, text)));
    }
    /// Drops the client without a close frame (the emulator went away)
    void Drop()
    {
        if (_socket != nullptr)
            _socket->abort();
        _socket = nullptr;
    }
    void Stop()
    {
        Drop();
        _server.close();
    }

    std::function<void(const std::string&)> onText;
    int upgrades = 0;
    std::string userAgent;

private:
    void OnRead(QTcpSocket* socket)
    {
        _buffer += socket->readAll().toStdString();
        if (!_upgraded)
        {
            const std::size_t end = _buffer.find("\r\n\r\n");
            if (end == std::string::npos)
                return;
            const std::string head = _buffer.substr(0, end + 4);
            _buffer.erase(0, end + 4);
            userAgent = unreal::ws::HeaderValue(head, "User-Agent");
            const std::string accept = unreal::ws::AcceptKey(unreal::ws::HeaderValue(head, "Sec-WebSocket-Key"));
            socket->write(QByteArray::fromStdString("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                                    "Connection: Upgrade\r\nSec-WebSocket-Accept: " +
                                                    accept + "\r\n\r\n"));
            _upgraded = true;
            ++upgrades;
        }
        unreal::ws::Frame frame;
        int code = 0;
        while (unreal::ws::DecodeFrame(_buffer, frame, 1 << 20, &code) == unreal::ws::DecodeResult::Frame)
        {
            EXPECT_TRUE(frame.masked) << "a client masks every frame (RFC 6455 5.3)";
            if (frame.op == unreal::ws::Opcode::Text && onText)
                onText(frame.payload);
        }
    }

    QTcpServer _server;
    QTcpSocket* _socket = nullptr;
    std::string _buffer;
    bool _upgraded = false;
};

WsClient::Options Fast()
{
    WsClient::Options options;
    options.reconnectMinMs = 10;
    options.reconnectMaxMs = 40;
    options.connectTimeoutMs = 2000;
    return options;
}
}  // namespace

TEST(TtdStudioWsClient, UpgradesAndCarriesTextBothWays)
{
    FakeWsServer server;
    server.onText = [&server](const std::string& text) { server.SendText("echo:" + text); };
    WsClient client(Fast(), nullptr);
    QByteArray received;
    QObject::connect(&client, &WsClient::textReceived, [&received](const QByteArray& text) { received = text; });
    ASSERT_TRUE(client.Start(server.Url()));
    ASSERT_TRUE(QTest::qWaitFor([&] { return client.IsOpen(); }, 3000));
    EXPECT_EQ(server.userAgent, "unreal-ttd-studio");
    // Bigger than 125 and 65535 bytes: the 16- and 64-bit length forms
    for (int size : {5, 300, 70000})
    {
        const QByteArray text(size, 'x');
        ASSERT_TRUE(client.SendText(text));
        ASSERT_TRUE(QTest::qWaitFor([&] { return received.size() == size + 5; }, 3000)) << size;
        EXPECT_EQ(received, "echo:" + text);
    }
    client.Stop();
}

TEST(TtdStudioWsClient, ReconnectsAfterTheServerDrops)
{
    FakeWsServer server;
    WsClient client(Fast(), nullptr);
    int closes = 0;
    QObject::connect(&client, &WsClient::closed, [&closes](int, const QString&) { ++closes; });
    ASSERT_TRUE(client.Start(server.Url()));
    ASSERT_TRUE(QTest::qWaitFor([&] { return client.IsOpen(); }, 3000));
    server.Drop();
    ASSERT_TRUE(QTest::qWaitFor([&] { return client.Connections() == 2 && client.IsOpen(); }, 3000));
    EXPECT_GE(closes, 1);
    EXPECT_EQ(server.upgrades, 2);
    client.Stop();
}

TEST(TtdStudioWsClient, RefusesAnythingButWs)
{
    WsClient client(Fast(), nullptr);
    EXPECT_FALSE(client.Start(QStringLiteral("http://127.0.0.1:1/x")));
    EXPECT_FALSE(client.Error().isEmpty());
}

TEST(TtdStudioConnection, MatchesResultsToCallsAndFailsThemWhenTheLinkDrops)
{
    FakeWsServer server;
    QByteArray lastRid;
    server.onText = [&server](const std::string& text) {
        const QJsonObject message = QJsonDocument::fromJson(QByteArray::fromStdString(text)).object();
        if (message.value("op").toString() != QLatin1String("call"))
            return;
        if (message.value("path").toString() == QLatin1String("/hang"))
            return;  // never answered: failed by the drop
        const QJsonObject result{{"op", "result"}, {"rid", message.value("rid")}, {"status", 200},
                                 {"body", QJsonObject{{"path", message.value("path")}}}};
        server.SendText(QJsonDocument(result).toJson(QJsonDocument::Compact).toStdString());
    };
    StudioConnection connection;
    ASSERT_TRUE(connection.Start(server.Url()));
    ASSERT_TRUE(QTest::qWaitFor([&] { return connection.IsOpen(); }, 3000));

    QStringList answers;
    int hangStatus = -1;
    connection.Call("GET", "/a", QJsonValue(), [&answers](int status, const QJsonValue& body) {
        answers << QStringLiteral("%1 %2").arg(status).arg(body.toObject().value("path").toString());
    });
    connection.Call("GET", "/hang", QJsonValue(), [&hangStatus](int status, const QJsonValue&) { hangStatus = status; });
    connection.Call("GET", "/b", QJsonValue(), [&answers](int status, const QJsonValue& body) {
        answers << QStringLiteral("%1 %2").arg(status).arg(body.toObject().value("path").toString());
    });
    ASSERT_TRUE(QTest::qWaitFor([&] { return answers.size() == 2; }, 3000));
    EXPECT_EQ(answers, (QStringList{"200 /a", "200 /b"}));
    EXPECT_EQ(hangStatus, -1);
    EXPECT_GE(connection.LastRoundTripMs(), 0);

    server.Stop();
    ASSERT_TRUE(QTest::qWaitFor([&] { return hangStatus != -1; }, 3000));
    EXPECT_EQ(hangStatus, 0) << "a call the link could not carry answers 0";
    EXPECT_FALSE(connection.IsOpen());

    // While down a call answers 0 at once (later, on this thread)
    int downStatus = -1;
    connection.Call("GET", "/c", QJsonValue(), [&downStatus](int status, const QJsonValue&) { downStatus = status; });
    EXPECT_EQ(downStatus, -1);
    ASSERT_TRUE(QTest::qWaitFor([&] { return downStatus != -1; }, 1000));
    EXPECT_EQ(downStatus, 0);
    connection.Stop();
}

}  // namespace studio
