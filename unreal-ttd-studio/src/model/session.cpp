#include "model/session.h"

#include "net/connection.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace studio
{
namespace
{
const QString kPosition = QStringLiteral("ttd.position");
const QString kBranches = QStringLiteral("ttd.branches");
const QString kRunState = QStringLiteral("run.state");

bool Ok(int status)
{
    return status >= 200 && status < 300;
}

QString ErrorText(int status, const QJsonValue& body)
{
    if (status == 0)
        return QStringLiteral("not connected");
    const QJsonObject o = body.toObject();
    QString text = o.value("message").toString();
    if (text.isEmpty())
        text = o.value("error").toString();
    if (text.isEmpty())
        text = QStringLiteral("HTTP %1").arg(status);
    return text;
}

QImage DecodePicture(const QJsonValue& body)
{
    const QByteArray data = QByteArray::fromBase64(body.toObject().value("data").toString().toLatin1());
    return data.isEmpty() ? QImage() : QImage::fromData(data, "PNG");
}
}  // namespace

Session::Session(Connection& connection, QObject* parent) : QObject(parent), _connection(connection)
{
    // The UI clock: changes collect between its ticks and leave as one `changed` (one transaction for every widget)
    _commitTimer.setInterval(kCommitMs);
    _commitTimer.setTimerType(Qt::PreciseTimer);
    connect(&_commitTimer, &QTimer::timeout, this, &Session::Commit);
    connect(&_connection, &Connection::openChanged, this, [this] { Mark(kConnectionChange); });
    _playTimer.setInterval(16);
    _playTimer.setTimerType(Qt::PreciseTimer);
    connect(&_playTimer, &QTimer::timeout, this, &Session::OnPlayTick);
    connect(&_connection, &Connection::openChanged, this, &Session::OnOpen);
    connect(&_connection, &Connection::topicState, this, &Session::OnTopic);
    connect(&_connection, &Connection::instanceGone, this, [this](const QString& instance) {
        if (instance != _instance)
            return;
        Detach();
        ListInstances();
    });
    if (_connection.IsOpen())
        OnOpen(true);
}

void Session::SetPreferredInstance(const QString& instance)
{
    _preferred = instance;
}

QString Session::Route(const QString& tail) const
{
    return QStringLiteral("/api/v1/emulator/%1/%2").arg(_instance, tail);
}

void Session::SetError(const QString& error)
{
    if (_lastError == error)
        return;
    _lastError = error;
    Mark(kErrorChange);
}

/// region <Attach>

void Session::OnOpen(bool open)
{
    if (!open)
    {
        Detach();
        return;
    }
    _connection.Subscribe({kPosition, kBranches, kRunState}, 30);
    ListInstances();
}

void Session::ListInstances()
{
    const quint64 generation = _generation;
    _connection.Call("GET", "/api/v1/emulator", QJsonValue(), [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation || Attached())
            return;
        if (!Ok(status))
        {
            SetError(ErrorText(status, body));
            return;
        }
        const QJsonArray list = body.toObject().value("emulators").toArray();
        QJsonObject chosen;
        for (const QJsonValue& item : list)
        {
            const QJsonObject e = item.toObject();
            if (!_preferred.isEmpty() &&
                (e.value("id").toString() == _preferred || e.value("symbolic_id").toString() == _preferred))
                chosen = e;
        }
        if (chosen.isEmpty() && !list.isEmpty())
            chosen = list.first().toObject();
        if (chosen.isEmpty())
        {
            SetError(QStringLiteral("no emulator instance"));
            // An instance may come: ask again in a while (the connection stays open)
            QTimer::singleShot(1000, this, [this, generation] {
                if (generation == _generation && !Attached() && _connection.IsOpen())
                    ListInstances();
            });
            return;
        }
        const QString symbolic = chosen.value("symbolic_id").toString();
        const QString id = chosen.value("id").toString();
        // The run state until run.state changes (its value on subscribe came before the instance was known)
        _running = chosen.value("is_running").toBool() && !chosen.value("is_paused").toBool();
        Attach(id, symbolic.isEmpty() ? id.left(8) : symbolic);
    });
}

void Session::Attach(const QString& instance, const QString& label)
{
    _generation++;
    _instance = instance;
    _instanceLabel = label;
    SetError(QString());
    Mark(kAttachedChange);
    Mark(kRunStateChange);
    // The topics answered on subscribe, before the instance was known: ask for the cursor now
    const quint64 generation = _generation;
    _connection.Call("GET", Route("ttd/position"), QJsonValue(), [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation || !Ok(status) || _position.valid)
            return;
        const QJsonObject o = body.toObject();
        QJsonObject value{{"frame", o.value("current").toObject().value("frame")},
                          {"tinframe", o.value("current").toObject().value("tinframe")},
                          {"first", o.value("first_frame")},
                          {"end", o.value("session_end").toObject().value("frame")},
                          {"state", o.value("state")},
                          {"history", o.value("history")},
                          {"paused", o.value("paused")},
                          {"fps", o.value("fps")}};
        ApplyPosition(value);
    });
    RefreshBranches();
}

void Session::Detach()
{
    _generation++;
    const bool was = Attached();
    _instance.clear();
    _instanceLabel.clear();
    _position = Position{};
    _branches.clear();
    _lanes.clear();
    _branchRevision = -1;
    _branchesInFlight = _branchesAgain = false;
    _seekInFlight = false;
    _seekTarget = _seekSent = -1;
    _pictureInFlight = _pictureAgain = false;
    _running = false;
    if (_speed != 0)
    {
        _speed = 0;
        _playTimer.stop();
        Mark(kSpeedChange);
    }
    if (was)
    {
        Mark(kAttachedChange);
        Mark(kPositionChange);
        Mark(kBranchesChange);
        Mark(kRunStateChange);
    }
}

/// endregion </Attach>

void Session::Mark(unsigned changes)
{
    _dirty |= changes;
    if (!_commitTimer.isActive())
        _commitTimer.start();
}

void Session::Commit()
{
    // Ticks while there is something to send, stops on the first idle one
    if (_dirty == 0)
    {
        _commitTimer.stop();
        return;
    }
    const unsigned changes = _dirty;
    _dirty = 0;
    emit changed(changes);
}

/// region <Topics>

void Session::OnTopic(const QString& topic, const QString& instance, const QJsonValue& value)
{
    if (!Attached() || instance != _instance)
        return;
    if (topic == kPosition)
        ApplyPosition(value);
    else if (topic == kBranches)
    {
        const int revision = value.toObject().value("revision").toInt(-1);
        if (revision != _branchRevision)
        {
            _branchRevision = revision;
            RefreshBranches();
        }
    }
    else if (topic == kRunState)
    {
        const bool running = value.toObject().value("state").toString() == QLatin1String("running");
        if (running != _running)
        {
            _running = running;
            Mark(kRunStateChange);
        }
    }
}

void Session::ApplyPosition(const QJsonValue& value)
{
    const QJsonObject o = value.toObject();
    Position p;
    p.valid = true;
    p.frame = o.value("frame").toInteger();
    p.tinframe = o.value("tinframe").toInteger();
    p.first = o.value("first").toInteger();
    p.end = o.value("end").toInteger();
    p.state = o.value("state").toString();
    p.history = o.value("history").toBool();
    p.paused = o.value("paused").toBool(true);
    p.fps = o.value("fps").toDouble(50.0);
    if (p.fps <= 0)
        p.fps = 50.0;
    const QJsonObject branch = o.value("branch").toObject();
    p.branchId = branch.contains("id") ? branch.value("id").toInt() : -1;
    p.branchName = branch.value("name").toString();
    p.branchCount = o.value("branch_count").toInt(1);

    const bool moved = !_position.valid || p.frame != _position.frame || p.history != _position.history;
    const bool firstMoved = p.first != _position.first;
    const bool stateChanged = _position.valid && p.state != _position.state;
    _position = p;
    // The active branch records on: its end is the session's (as the branches verb says), and the branch table's
    // revision does not change for that
    bool grew = EnsureTrunk();
    for (Branch& b : _branches)
        if (b.active && _position.end > b.endFrame)
        {
            b.endFrame = _position.end;
            b.length = b.endFrame - std::max<qint64>(0, b.forkFrame);
            grew = true;
        }
    if ((firstMoved || grew) && !_branches.isEmpty())
    {
        _lanes = LayoutLanes(_branches, _position.first);
        Mark(kBranchesChange);
    }
    if (stateChanged)
        RefreshBranches();  // a recording paused or ended: the ends as the emulator has them
    Mark(kPositionChange);
    if (moved || _picture.isNull())
        RequestPicture();
}

bool Session::EnsureTrunk()
{
    // Before the first fork the emulator lists no branches ("the history is one line"): the trunk is still a lane
    if (!_branches.isEmpty() || !_position.valid || !_position.history)
        return false;
    Branch trunk;
    trunk.id = std::max(0, _position.branchId);
    trunk.name = _position.branchName;
    trunk.endFrame = _position.end;
    trunk.length = _position.end;
    trunk.active = true;
    _branches.append(trunk);
    return true;
}

void Session::RefreshBranches()
{
    if (!Attached())
        return;
    if (_branchesInFlight)
    {
        _branchesAgain = true;
        return;
    }
    _branchesInFlight = true;
    const quint64 generation = _generation;
    _connection.Call("GET", Route("ttd/branches?scope=all&limit=1000"), QJsonValue(),
                     [this, generation](int status, const QJsonValue& body) {
                         if (generation != _generation)
                             return;
                         _branchesInFlight = false;
                         if (Ok(status))
                         {
                             _branches = ParseBranches(body);
                             EnsureTrunk();
                             _lanes = LayoutLanes(_branches, _position.first);
                             Mark(kBranchesChange);
                         }
                         else if (status != 0)
                             SetError(ErrorText(status, body));
                         if (_branchesAgain)
                         {
                             _branchesAgain = false;
                             RefreshBranches();
                         }
                     });
}

/// endregion </Topics>

/// region <Actions>

qint64 Session::TargetFrame() const
{
    if (_seekTarget >= 0)
        return _seekTarget;
    if (_seekInFlight)
        return _seekSent;
    return _position.frame;
}

void Session::Seek(qint64 frame)
{
    if (!Attached() || !_position.valid)
        return;
    frame = std::clamp(frame, _position.first, std::max(_position.first, _position.end));
    if (_seekInFlight)
    {
        _seekTarget = frame == _seekSent ? -1 : frame;
        return;
    }
    if (frame == _position.frame && _position.state == QLatin1String("detached"))
        return;
    _seekTarget = frame;
    SendSeek();
}

void Session::SendSeek()
{
    const qint64 frame = _seekTarget;
    _seekTarget = -1;
    _seekInFlight = true;
    _seekSent = frame;
    const quint64 generation = _generation;
    _connection.Call("POST", Route("ttd/seek"), QJsonObject{{"frame", frame}},
                     [this, generation, frame](int status, const QJsonValue& body) {
                         if (generation != _generation)
                             return;
                         _seekInFlight = false;
                         const QJsonObject o = body.toObject();
                         if (Ok(status))
                         {
                             const QJsonObject at = o.value("arrived_at").toObject();
                             if (at.contains("frame") && _position.valid)
                             {
                                 // The topic confirms it at its rate; the cursor moves now
                                 _position.frame = at.value("frame").toInteger();
                                 _position.tinframe = at.value("tinframe").toInteger();
                                 _position.state = o.value("state").toString(_position.state);
                                 Mark(kPositionChange);
                                 RequestPicture();
                             }
                             if (o.value("halt_reason").toString() == QLatin1String("out_of_range") &&
                                 frame == _position.end && frame > _position.first && _seekTarget < 0)
                                 _seekTarget = frame - 1;  // the end itself is not a recorded frame: its last one
                             SetError(QString());
                         }
                         else
                             SetError(ErrorText(status, body));
                         if (_seekTarget >= 0)
                             SendSeek();
                     });
}

void Session::Step(int frames)
{
    SetSpeed(0);
    Seek(TargetFrame() + frames);
}

void Session::ToStart()
{
    SetSpeed(0);
    Seek(_position.first);
}

void Session::ToEnd()
{
    SetSpeed(0);
    Seek(_position.end);
}

void Session::SetSpeed(int speed)
{
    if (speed == _speed)
        return;
    if (speed != 0 && Attached() && _position.valid)
    {
        const bool atLiveEnd = TargetFrame() >= _position.end - 1 && _position.state != QLatin1String("detached");
        if (speed > 0 && atLiveEnd)
        {
            // Nothing recorded ahead: run the machine itself
            _connection.Call("POST", Route("resume"), QJsonObject{}, [](int, const QJsonValue&) {});
            speed = 0;
        }
        else if (_running)
            _connection.Call("POST", Route("pause"), QJsonObject{}, [](int, const QJsonValue&) {});
    }
    _speed = speed;
    if (_speed == 0)
        _playTimer.stop();
    else
    {
        _playAnchor = TargetFrame();
        _playClock.restart();
        _playTimer.start();
    }
    Mark(kSpeedChange);
}

void Session::OnPlayTick()
{
    if (_speed == 0 || !_position.valid)
        return;
    const double frames = static_cast<double>(_playClock.elapsed()) / 1000.0 * _position.fps * _speed;
    qint64 target = _playAnchor + static_cast<qint64>(std::llround(frames));
    bool done = false;
    if (target <= _position.first)
    {
        target = _position.first;
        done = true;
    }
    else if (target >= _position.end)
    {
        target = std::max(_position.first, _position.end - 1);
        done = true;
    }
    if (target != TargetFrame())
        Seek(target);
    if (done)
    {
        _speed = 0;
        _playTimer.stop();
        Mark(kSpeedChange);
    }
}

void Session::TogglePlay()
{
    if (_running)
        Pause();
    else
        SetSpeed(_speed != 0 ? 0 : 1);
}

void Session::Pause()
{
    SetSpeed(0);
    if (_running && Attached())
        _connection.Call("POST", Route("pause"), QJsonObject{}, [](int, const QJsonValue&) {});
}

void Session::Record()
{
    if (!Attached() || !_position.valid || Recording())
        return;
    SetSpeed(0);
    const QString route = _position.state == QLatin1String("detached") ? Route("ttd/resume") : Route("ttd/start");
    _connection.Call("POST", route, QJsonObject{}, [this](int status, const QJsonValue& body) {
        SetError(Ok(status) ? QString() : ErrorText(status, body));
    });
}

void Session::SwitchBranch(int branchId, qint64 frame)
{
    if (!Attached())
        return;
    SetSpeed(0);
    const quint64 generation = _generation;
    _connection.Call("POST", Route(QStringLiteral("ttd/branches/%1/switch").arg(branchId)), QJsonObject{},
                     [this, generation, frame](int status, const QJsonValue& body) {
                         if (generation != _generation)
                             return;
                         if (!Ok(status))
                         {
                             SetError(ErrorText(status, body));
                             return;
                         }
                         SetError(QString());
                         const QJsonObject at = body.toObject().value("arrived_at").toObject();
                         if (at.contains("frame") && _position.valid)
                         {
                             _position.frame = at.value("frame").toInteger();
                             Mark(kPositionChange);
                         }
                         RefreshBranches();
                         if (frame >= 0)
                             Seek(frame);
                         else
                             RequestPicture();
                     });
}

/// endregion </Actions>

/// region <Picture>

void Session::RequestPicture()
{
    if (!Attached() || !_position.valid)
        return;
    if (_pictureInFlight)
    {
        _pictureAgain = true;
        return;
    }
    _pictureInFlight = true;
    const quint64 generation = _generation;
    const qint64 frame = _position.frame;
    auto done = [this, generation, frame](const QImage& image) {
        if (generation != _generation)
            return;
        _pictureInFlight = false;
        if (!image.isNull())
        {
            _picture = image;
            _pictureFrame = frame;
            Mark(kPictureChange);
        }
        if (_pictureAgain)
        {
            _pictureAgain = false;
            RequestPicture();
        }
    };
    auto live = [this, done]() {
        _connection.Call("GET", Route("capture/screen?area=full"), QJsonValue(),
                         [done](int status, const QJsonValue& body) { done(Ok(status) ? DecodePicture(body) : QImage()); });
    };
    // A running machine: its presented frame (cheap, never parks it). Paused in the history: that frame exactly
    if (_running || !_position.history)
    {
        live();
        return;
    }
    _connection.Call("POST", Route("ttd/screen-at"),
                     QJsonObject{{"frame", frame}, {"format", "png"}},
                     [this, generation, done, live](int status, const QJsonValue& body) {
                         if (generation != _generation)
                             return;
                         const QImage image = Ok(status) ? DecodePicture(body) : QImage();
                         if (image.isNull())
                             live();
                         else
                             done(image);
                     });
}

/// endregion </Picture>

}  // namespace studio
