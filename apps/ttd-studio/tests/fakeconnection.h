// A Connection the tests drive: calls are recorded and answered by the test, topics pushed by hand
#pragma once

#include "net/connection.h"

#include <QJsonValue>
#include <QVector>

namespace studio::test
{

// No Q_OBJECT: it adds no signals or slots (and the header is not in the target's sources, so moc would not see it)
class FakeConnection : public Connection
{
public:
    struct Call
    {
        QString method;
        QString path;
        QJsonValue body;
        Reply reply;
        bool answered = false;
    };

    void Call(const QString& method, const QString& path, const QJsonValue& body, Reply reply) override
    {
        calls.append({method, path, body, std::move(reply)});
    }
    void Subscribe(const QStringList& topics, int maxHz) override
    {
        subscribed += topics;
        this->maxHz = maxHz;
    }
    [[nodiscard]] bool IsOpen() const override
    {
        return open;
    }

    void SetOpen(bool value)
    {
        open = value;
        emit openChanged(value);
    }
    void Push(const QString& topic, const QString& instance, const QJsonValue& value)
    {
        emit topicState(topic, instance, value);
    }
    /// The calls not answered yet whose path (its query included) contains pathPart; a part ending in '$' matches the
    /// path's end ("/api/v1/emulator$": the instance list only)
    QVector<int> Pending(const QString& pathPart) const
    {
        QVector<int> out;
        const bool atEnd = pathPart.endsWith(QLatin1Char('$'));
        const QString part = atEnd ? pathPart.chopped(1) : pathPart;
        for (int i = 0; i < calls.size(); ++i)
            if (!calls[i].answered && (atEnd ? calls[i].path.endsWith(part) : calls[i].path.contains(part)))
                out.append(i);
        return out;
    }
    /// Answers the oldest pending call to a path; false when there is none
    bool Answer(const QString& pathPart, int status, const QJsonValue& body)
    {
        const QVector<int> pending = Pending(pathPart);
        if (pending.isEmpty())
            return false;
        // The reply out of the list first: it may make calls, and the list growing would free it while it runs (ASan,
        // as StudioConnection takes its pending reply out before calling it)
        auto& call = calls[pending.first()];
        call.answered = true;
        const Reply reply = std::move(call.reply);
        reply(status, body);
        return true;
    }
    int Count(const QString& pathPart) const
    {
        int n = 0;
        for (const auto& call : calls)
            n += call.path.contains(pathPart) ? 1 : 0;
        return n;
    }

    QVector<struct Call> calls;
    QStringList subscribed;
    int maxHz = 0;
    bool open = false;
};

}  // namespace studio::test
