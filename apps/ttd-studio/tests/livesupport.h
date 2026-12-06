// The live tests' common part (live_test.cpp, live_session_test.cpp): the studio attached to the instance
// tools/verification/ttd-studio/live_acceptance.py prepared, over a real WebSocket. Skipped unless
// UNREAL_STUDIO_LIVE_URL is set.
#pragma once

#include "model/session.h"
#include "net/connection.h"

#include <QJsonObject>
#include <QStringList>
#include <QTest>

#include <string>

namespace studio::live
{

constexpr int kWaitMs = 30000;

inline QString Env(const char* name)
{
    return qEnvironmentVariable(name);
}

inline bool Skip()
{
    return Env("UNREAL_STUDIO_LIVE_URL").isEmpty();
}

/// The real connection, every call the models make written down ("GET ttd/timeline?...", the route after the
/// instance) and the position topic's events counted
class CountingConnection : public Connection
{
public:
    explicit CountingConnection(StudioConnection& wire) : _wire(wire)
    {
        connect(&wire, &Connection::openChanged, this, &Connection::openChanged);
        connect(&wire, &Connection::instanceGone, this, &Connection::instanceGone);
        connect(&wire, &Connection::topicState, this,
                [this](const QString& topic, const QString& instance, const QJsonValue& value) {
                    if (topic == QLatin1String("ttd.position"))
                        ++positionEvents;
                    emit topicState(topic, instance, value);
                });
    }

    void Call(const QString& method, const QString& path, const QJsonValue& body, Reply reply) override
    {
        // /api/v1/emulator/<id>/ttd/... -> ttd/...; other routes whole
        const qsizetype ttd = path.indexOf(QLatin1String("/ttd/"));
        calls.append(method + QLatin1Char(' ') + (ttd >= 0 ? path.mid(ttd + 1) : path));
        ++pending;
        _wire.Call(method, path, body, [this, reply = std::move(reply)](int status, const QJsonValue& answer) {
            --pending;
            reply(status, answer);
        });
    }
    void Subscribe(const QStringList& topics, int maxHz) override
    {
        _wire.Subscribe(topics, maxHz);
    }
    [[nodiscard]] bool IsOpen() const override
    {
        return _wire.IsOpen();
    }

    /// Calls since `from` whose route starts with `route` ("ttd/timeline", "ttd/screen-at")
    [[nodiscard]] int Count(const QString& route, int from = 0) const
    {
        int n = 0;
        for (int i = from; i < calls.size(); ++i)
            if (calls[i].section(QLatin1Char(' '), 1).startsWith(route))
                ++n;
        return n;
    }

    QStringList calls;
    int positionEvents = 0;
    int pending = 0;  // calls not answered yet

private:
    StudioConnection& _wire;
};

/// The session attached to the script's instance; direct calls go past the models (not counted)
struct LiveBase
{
    StudioConnection wire;
    CountingConnection connection{wire};
    Session session{connection};

    LiveBase()
    {
        session.SetPreferredInstance(Env("UNREAL_STUDIO_LIVE_INSTANCE"));
        wire.Start(Env("UNREAL_STUDIO_LIVE_URL"));
    }

    /// Attached, the position known
    bool Ready()
    {
        return QTest::qWaitFor([this] { return session.Attached() && session.GetPosition().valid; }, kWaitMs);
    }

    /// One verb asked directly (no model): the answer's body, status in `status`
    QJsonValue Call(const QString& method, const QString& tail, const QJsonValue& body = {}, int* status = nullptr)
    {
        QJsonValue answer;
        int code = -1;
        wire.Call(method, session.Route(tail), body, [&](int s, const QJsonValue& b) {
            code = s;
            answer = b;
        });
        if (!QTest::qWaitFor([&] { return code >= 0; }, kWaitMs))
            code = 0;  // no answer: as not connected
        if (status != nullptr)
            *status = code;
        return answer;
    }

    /// The playhead there (the machine detached at that moment: at the first instruction boundary from it)
    bool SeekTo(qint64 frame, qint64 tinframe = 0)
    {
        session.SeekExact(frame, tinframe);
        return QTest::qWaitFor(
            [&] {
                const Position& p = session.GetPosition();
                return p.frame == frame && p.tinframe >= tinframe && p.state == QLatin1String("detached") &&
                       session.TargetFrame() == frame;
            },
            kWaitMs);
    }

    /// Where the playhead is (a failure's message)
    std::string Where()
    {
        const Position& p = session.GetPosition();
        return QStringLiteral("at %1:%2 (target %3), %4 .. %5, %6, branch %7")
            .arg(p.frame)
            .arg(p.tinframe)
            .arg(session.TargetFrame())
            .arg(p.first)
            .arg(p.end)
            .arg(p.state)
            .arg(p.branchId)
            .toStdString();
    }
};

}  // namespace studio::live
