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
const QString kBookmarks = QStringLiteral("ttd.bookmarks");
const QString kViewport = QStringLiteral("video.viewport");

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

}  // namespace

QImage Session::DecodePicture(const QJsonValue& body)
{
    const QByteArray data = QByteArray::fromBase64(body.toObject().value("data").toString().toLatin1());
    return data.isEmpty() ? QImage() : QImage::fromData(data, "PNG");
}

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
    _connection.Subscribe({kPosition, kBranches, kRunState, kBookmarks, kViewport}, 30);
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
    RefreshMarks();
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
    _marks.clear();
    _markRevision = -1;
    _marksInFlight = _marksAgain = false;
    _inputSpans.clear();
    _inputsCut = _inputsInFlight = _inputsAgain = false;
    _inputsEnd = -1;
    _inputsBranch = -2;
    _barriers.clear();
    _barriersInFlight = _barriersAgain = false;
    _seekInFlight = _pauseInFlight = _playAfterSeek = _playing = _resumeSent = _resumeSeen = _resumeAnswered = false;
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
        Mark(kMarksChange);
        Mark(kInputsChange);
        Mark(kBarriersChange);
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
            if (_position.valid && _position.history)
            {
                RefreshInputs();  // a branch made with its input, a lineage cut back
                RefreshBarriers();
            }
        }
    }
    else if (topic == kBookmarks)
    {
        const qint64 revision = value.toObject().value("revision").toInteger(-1);
        if (revision != _markRevision)
        {
            _markRevision = revision;
            RefreshMarks();
        }
    }
    else if (topic == kViewport)
        ApplyViewport(value);
    else if (topic == kRunState)
    {
        const bool running = value.toObject().value("state").toString() == QLatin1String("running");
        if (running && _resumeAnswered)
            _resumeSeen = true;
        // The machine stopped by itself (the line's end, a breakpoint, another client's pause): the play is over. Not
        // while a pause, seek or resume of ours is on its way, nor on a "paused" sent before our resume was seen
        // running (the topic lags the calls: that one is the pause before the seek, not a stop)
        if (!running && _playing && _resumeSent && _resumeSeen && !_pauseInFlight && !_seekInFlight &&
            _seekTarget < 0 && !_playAfterSeek)
        {
            _playing = false;
            _resumeSent = _resumeAnswered = false;
            Mark(kSpeedChange);
        }
        if (running != _running)
        {
            _running = running;
            Mark(kRunStateChange);
        }
    }
}

void Session::ApplyViewport(const QJsonValue& value)
{
    // The window shows the frame cropped to the overscan viewport; the preview shows the same
    const QJsonObject o = value.toObject();
    const QJsonObject crop = o.value("crop").toObject();
    const QStringList frame = o.value("framebuffer").toString().split(QLatin1Char('x'));
    QRect rect;
    QSize size;
    if (!crop.isEmpty() && frame.size() == 2)
    {
        rect = QRect(crop.value("x").toInt(), crop.value("y").toInt(), crop.value("width").toInt(),
                     crop.value("height").toInt());
        size = QSize(frame[0].toInt(), frame[1].toInt());
    }
    if (rect == _viewCrop && size == _frameSize)
        return;
    _viewCrop = rect;
    _frameSize = size;
    if (!_rawPicture.isNull())
    {
        _picture = Cropped(_rawPicture);
        Mark(kPictureChange);
    }
}

QImage Session::Cropped(const QImage& image) const
{
    // Only a picture of the frame the crop belongs to (a frame of another size: as it is)
    if (_viewCrop.isEmpty() || image.size() != _frameSize || _viewCrop == image.rect() ||
        !image.rect().contains(_viewCrop))
        return image;
    return image.copy(_viewCrop);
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
    // The input track follows the lineage: another branch, a recording that paused or ended, one that grew
    if (!_position.history)
    {
        if (!_inputSpans.isEmpty())
        {
            _inputSpans.clear();
            _inputsCut = false;
            Mark(kInputsChange);
        }
        if (!_barriers.isEmpty())
        {
            _barriers.clear();
            Mark(kBarriersChange);
        }
        _inputsBranch = -2;
    }
    else if (_position.branchId != _inputsBranch || stateChanged ||
             (Recording() && _position.end >= _inputsEnd + kInputsEveryFrames))
    {
        // The barriers follow the lineage the same way (a tape started, a disk written while it recorded)
        RefreshInputs();
        RefreshBarriers();
    }
    Mark(kPositionChange);
    if (moved || _picture.isNull())
        RequestPicture();
}

bool Session::PastFrames(qint64& first, qint64& last) const
{
    if (!_position.valid || !_position.history)
        return false;
    qint64 end = _position.end;
    for (const Branch& b : _branches)
        if (b.active)
            end = std::max(end, b.endFrame);
    first = _position.first;
    last = end - 1;  // the frames that ended: the one the end stands in has not
    return last >= first;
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

void Session::ReadTrunkAlone()
{
    // The list is empty before the first fork; main's name, tags, note, pin and color come from its branch-info
    const quint64 generation = _generation;
    _connection.Call("GET", Route(QStringLiteral("ttd/branches/0")), QJsonValue(),
                     [this, generation](int status, const QJsonValue& body) {
                         if (generation != _generation || !Ok(status) || _branches.size() != 1)
                             return;
                         const QVector<Branch> rows =
                             ParseBranches(QJsonObject{{"branches", QJsonArray{body.toObject().value("branch")}}});
                         if (rows.isEmpty())
                             return;
                         Branch& trunk = _branches.first();
                         trunk.name = rows.first().name;
                         trunk.tags = rows.first().tags;
                         trunk.note = rows.first().note;
                         trunk.pinned = rows.first().pinned;
                         trunk.color = rows.first().color;
                         Mark(kBranchesChange);
                     });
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
                             const bool alone = _branches.isEmpty();
                             EnsureTrunk();
                             _lanes = LayoutLanes(_branches, _position.first);
                             Mark(kBranchesChange);
                             if (alone && !_branches.isEmpty())
                                 ReadTrunkAlone();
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
    SeekExact(frame, 0);
}

void Session::SeekExact(qint64 frame, qint64 tinframe)
{
    if (!Attached() || !_position.valid)
        return;
    frame = std::clamp(frame, _position.first, std::max(_position.first, _position.end));
    tinframe = std::max<qint64>(0, tinframe);
    // The machine going (1x play, or run by someone else): it stops first, the seek goes once the pause is answered.
    // Sent together, the pause could land after the seek and after the resume a play on asks for: it then stood still
    if (MachineGoing())
        HaltThen([this] {
            if (_seekTarget >= 0 && !_seekInFlight)
                SendSeek();
            else if (!_seekInFlight && _playAfterSeek)
            {
                _playAfterSeek = false;
                PlayRealtime();
            }
        });
    if (_pauseInFlight)
    {
        _seekTarget = frame;
        _seekTargetTin = tinframe;
        return;
    }
    if (_seekInFlight)
    {
        const bool same = frame == _seekSent && tinframe == _seekSentTin;
        _seekTarget = same ? -1 : frame;
        _seekTargetTin = tinframe;
        return;
    }
    if (frame == _position.frame && tinframe == _position.tinframe && _position.state == QLatin1String("detached"))
        return;
    _seekTarget = frame;
    _seekTargetTin = tinframe;
    SendSeek();
}

void Session::MoveTo(qint64 frame)
{
    if (!Attached() || !_position.valid)
        return;
    if (_speed != 0)
    {
        // Played by seeks at a speed: the clock starts again from the new frame
        _playAnchor = std::clamp(frame, _position.first, std::max(_position.first, _position.end - 1));
        _playClock.restart();
        Seek(_playAnchor);
        return;
    }
    // 1x: the play is the studio's own mode, not the machine's run state as last heard (the topic lags: a click right
    // after play, or while the pause before the last seek is still reported, read as "paused" and the play stopped).
    // The machine stops for the seek and resumes once the seek has landed on the new frame
    Seek(frame);
    if (!_playing)
        return;
    if (_seekInFlight || _pauseInFlight || _seekTarget >= 0)
        _playAfterSeek = true;  // resumes once the pause and the last seek are answered
    else
        PlayRealtime();  // already there: nothing to seek, the machine just goes on
}

void Session::SendSeek()
{
    const qint64 frame = _seekTarget;
    const qint64 tinframe = _seekTargetTin;
    _seekTarget = -1;
    _seekTargetTin = 0;
    _seekInFlight = true;
    _seekSent = frame;
    _seekSentTin = tinframe;
    const quint64 generation = _generation;
    // Frame F's start, the point the emulator names F (F - 1's end): the picture there is F - 1's, the cursor F,
    // as the position topic says after any run. A hit or a link names a T-state inside the frame
    _connection.Call("POST", Route("ttd/seek"), QJsonObject{{"frame", frame}, {"tinframe", tinframe}},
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
                         else if (_playAfterSeek)
                         {
                             _playAfterSeek = false;
                             if (Ok(status))
                                 PlayRealtime();
                             else
                                 StopPlaying();
                         }
                     });
}

void Session::PlayRealtime()
{
    // The machine itself plays the history forward on its line, paced by its sound like any run, heard; it pauses
    // at the line's end by itself. A plain resume: TTD's resume would fork a branch
    if (!_playing)
        return;  // paused meanwhile
    _resumeSent = true;
    _resumeSeen = _resumeAnswered = false;
    const quint64 generation = _generation;
    _connection.Call("POST", Route("resume"), QJsonObject{}, [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation)
            return;
        if (Ok(status))
        {
            _resumeAnswered = _resumeSent;  // a "running" heard from now on is this resume's
            return;
        }
        SetError(ErrorText(status, body));
        StopPlaying();
    });
}

bool Session::MachineGoing() const
{
    // Resumed by us (its "running" may not be heard yet) or heard running, on the history's line
    return (_running || _resumeSent) && _position.state == QLatin1String("detached");
}

void Session::HaltThen(std::function<void()> then)
{
    _running = false;
    _resumeSent = _resumeAnswered = false;
    _pauseInFlight = true;
    Mark(kRunStateChange);
    const quint64 generation = _generation;
    _connection.Call("POST", Route("pause"), QJsonObject{}, [this, generation, then](int, const QJsonValue&) {
        if (generation != _generation)
            return;
        _pauseInFlight = false;
        then();
    });
}

void Session::StopPlaying()
{
    const bool was = _playing;
    _playing = false;
    _playAfterSeek = false;
    if (MachineGoing() && !_pauseInFlight)
        HaltThen([this] {
            if (_seekTarget >= 0 && !_seekInFlight)
                SendSeek();
        });
    if (was)
        Mark(kSpeedChange);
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
    if (speed != 0 && speed != _rate)
    {
        _rate = speed;
        Mark(kSpeedChange);
    }
    if (speed != 1 || !_position.history)
        StopPlaying();  // any other mode ends the 1x play (K, a step, a shuttle speed)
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
        else if (speed == 1 && _position.history)
        {
            // 1x: the machine plays the recording in real time with its sound, not a train of seeks. Off the
            // history's line (not detached yet, a seek on its way) it first goes to the playhead
            if (_playing)
                return;
            _playing = true;
            Mark(kSpeedChange);
            if (_position.state == QLatin1String("detached") && !_seekInFlight && !_pauseInFlight && _seekTarget < 0)
                PlayRealtime();
            else
            {
                _playAfterSeek = true;
                const qint64 at = TargetFrame();
                if (!_seekInFlight && !_pauseInFlight)
                {
                    _seekTarget = at;
                    SendSeek();
                }
            }
            speed = 0;
        }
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
    // Play always plays forward (owner, 2026-12-04): forward it pauses; stopped or playing backward it plays forward,
    // at the shuttle's forward rate (1x after a backward one)
    if (_playing || _running || _speed > 0)
        Pause();
    else
        SetSpeed(_rate > 0 ? _rate : 1);
}

void Session::Pause()
{
    SetSpeed(0);
    // The machine run by someone else (no play of ours): it stops too
    if (Attached() && _running && !_pauseInFlight)
        HaltThen([this] {
            if (_seekTarget >= 0 && !_seekInFlight)
                SendSeek();
        });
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

void Session::SwitchBranch(int branchId, qint64 frame, std::function<void()> then)
{
    if (!Attached())
        return;
    // The mode survives the switch (owner, 2026-12-03: a click moves the playhead, never changes the mode): the play
    // stops for it and goes on from the arrival (or the clicked frame) at the same speed
    const bool playing = _playing;
    const int speed = _speed;
    _playing = _playAfterSeek = false;
    if (_speed != 0)
    {
        _speed = 0;
        _playTimer.stop();
    }
    Mark(kSpeedChange);
    const quint64 generation = _generation;
    auto send = [this, generation, branchId, frame, playing, speed, then = std::move(then)]() {
    _connection.Call("POST", Route(QStringLiteral("ttd/branches/%1/switch").arg(branchId)), QJsonObject{},
                     [this, generation, frame, playing, speed, then](int status, const QJsonValue& body) {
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
                         if (speed != 0)
                             SetSpeed(speed);
                         else if (playing)
                         {
                             _playing = true;
                             Mark(kSpeedChange);
                             if (_seekInFlight || _pauseInFlight || _seekTarget >= 0)
                                 _playAfterSeek = true;
                             else
                                 PlayRealtime();
                         }
                         if (then)
                             then();
                     });
    };
    if (MachineGoing() && !_pauseInFlight)
        HaltThen(send);
    else
        send();
}

void Session::UpdateBranch(int branchId, const QJsonObject& changes)
{
    if (!Attached() || changes.isEmpty())
        return;
    const quint64 generation = _generation;
    _connection.Call("PATCH", Route(QStringLiteral("ttd/branches/%1").arg(branchId)), changes,
                     [this, generation](int status, const QJsonValue& body) {
                         if (generation != _generation)
                             return;
                         SetError(Ok(status) ? QString() : ErrorText(status, body));
                         RefreshBranches();
                     });
}

void Session::RenameBranch(int branchId, const QString& name)
{
    if (!name.trimmed().isEmpty())
        UpdateBranch(branchId, QJsonObject{{"name", name.trimmed()}});
}

void Session::SetBranchColor(int branchId, int color)
{
    UpdateBranch(branchId, QJsonObject{{"color", color}});
}

void Session::SetBranchTags(int branchId, const QStringList& tags)
{
    UpdateBranch(branchId, QJsonObject{{"tags", tags.isEmpty() ? QJsonValue(QStringLiteral(""))
                                                               : QJsonValue(QJsonArray::fromStringList(tags))}});
}

void Session::SetBranchNote(int branchId, const QString& note)
{
    UpdateBranch(branchId, QJsonObject{{"note", note}});
}

void Session::SetBranchPinned(int branchId, bool pinned)
{
    UpdateBranch(branchId, QJsonObject{{"pinned", pinned}});
}

QVector<int> Session::Subtree(int branchId) const
{
    QVector<int> out;
    for (int i = 0; i < _branches.size(); ++i)
        if (_branches[i].id == branchId)
            out.append(i);
    // Breadth first: each found branch adds its children
    for (int k = 0; k < out.size(); ++k)
        for (int i = 0; i < _branches.size(); ++i)
            if (_branches[i].parent == _branches[out[k]].id && _branches[i].id != _branches[out[k]].id)
                out.append(i);
    return out;
}

void Session::DeleteBranch(int branchId)
{
    if (!Attached())
        return;
    const auto it = std::find_if(_branches.begin(), _branches.end(), [&](const Branch& b) { return b.id == branchId; });
    if (it == _branches.end())
        return;
    const Branch branch = *it;
    const quint64 generation = _generation;
    auto done = [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation)
            return;
        SetError(Ok(status) ? QString() : ErrorText(status, body));
        RefreshBranches();
        RefreshMarks();
        RequestPicture();
    };
    if (branch.parent < 0)
    {
        // The trunk holds everything: the whole history goes, the machine stays where it is
        StopPlaying();
        auto invalidate = [this, generation, done] {
            if (generation != _generation)
                return;
            _connection.Call("POST", Route("ttd/invalidate"),
                             QJsonObject{{"reason", QStringLiteral("TTD Studio: main deleted")}}, done);
        };
        if (Recording())
            _connection.Call("POST", Route("ttd/stop"), QJsonObject{},
                             [this, generation, invalidate, done](int status, const QJsonValue& body) {
                                 if (generation != _generation)
                                     return;
                                 if (Ok(status))
                                     invalidate();
                                 else
                                     done(status, body);
                             });
        else
            invalidate();
        return;
    }
    auto remove = [this, generation, branchId, done] {
        if (generation != _generation)
            return;
        // 404: already gone (a branch that recorded nothing since its fork goes when the machine leaves it)
        _connection.Call("DELETE", Route(QStringLiteral("ttd/branches/%1?force=true").arg(branchId)), QJsonValue(),
                         [done](int status, const QJsonValue& body) { done(status == 404 ? 200 : status, body); });
    };
    // The emulator keeps the machine's own line: step off it first, to the parent where this branch left it
    if (branch.active || branch.onLineage)
        SwitchBranch(branch.parent, branch.forkFrame, remove);
    else
        remove();
}

void Session::CreateBranchHere(const QString& name)
{
    if (!Attached() || !_position.valid || !_position.history)
        return;
    StopPlaying();
    QJsonObject body{{"frame", _position.frame},
                     {"tinframe", _position.tinframe},
                     {"created_by", QStringLiteral("ttd-studio")},
                     {"reason", QStringLiteral("TTD Studio: new branch at the playhead")}};
    if (!name.trimmed().isEmpty())
        body.insert("name", name.trimmed());
    const quint64 generation = _generation;
    auto send = [this, generation, body] {
        if (generation != _generation)
            return;
        _connection.Call("POST", Route("ttd/branches"), body, [this, generation](int status, const QJsonValue& answer) {
            if (generation != _generation)
                return;
            const QJsonObject o = answer.toObject();
            if (!Ok(status))
                SetError(ErrorText(status, answer));
            else if (o.value("needs_decision").toBool())
                SetError(QStringLiteral("A medium changed since this moment: create the branch from the emulator, "
                                        "where it asks what to do with it"));
            else
                SetError(QString());
            RefreshBranches();
            RequestPicture();
        });
    };
    if (MachineGoing() && !_pauseInFlight)
        HaltThen(send);
    else
        send();
}

void Session::SwitchBack()
{
    if (!Attached() || !_position.valid || !_position.history)
        return;
    StopPlaying();
    const quint64 generation = _generation;
    auto send = [this, generation] {
        if (generation != _generation)
            return;
        _connection.Call("POST", Route("ttd/branches/switch"), QJsonObject{{"to", QStringLiteral("previous")}},
                         [this, generation](int status, const QJsonValue& answer) {
                             if (generation != _generation)
                                 return;
                             SetError(Ok(status) ? QString() : ErrorText(status, answer));
                             const QJsonObject at = answer.toObject().value("arrived_at").toObject();
                             if (Ok(status) && at.contains("frame") && _position.valid)
                             {
                                 _position.frame = at.value("frame").toInteger();
                                 Mark(kPositionChange);
                             }
                             RefreshBranches();
                             RequestPicture();
                         });
    };
    if (MachineGoing() && !_pauseInFlight)
        HaltThen(send);
    else
        send();
}

void Session::PruneBranches(const QJsonObject& filter, bool dryRun, std::function<void(bool, const QJsonObject&)> done)
{
    if (!Attached())
        return;
    QJsonObject body = filter;
    body.insert("dry_run", dryRun);
    const quint64 generation = _generation;
    _connection.Call("POST", Route("ttd/branches/prune"), body,
                     [this, generation, dryRun, done = std::move(done)](int status, const QJsonValue& answer) {
                         if (generation != _generation)
                             return;
                         const bool ok = Ok(status);
                         SetError(ok ? QString() : ErrorText(status, answer));
                         if (ok && !dryRun)
                         {
                             RefreshBranches();
                             RefreshMarks();
                         }
                         if (done)
                             done(ok, answer.toObject());
                     });
}

void Session::SaveHistory(const QString& path, bool lineage, std::function<void(bool, const QString&)> done)
{
    if (!Attached() || path.isEmpty())
        return;
    const quint64 generation = _generation;
    _connection.Call("POST", Route("ttd/dump"), QJsonObject{{"path", path}, {"lineage", lineage}},
                     [this, generation, done = std::move(done)](int status, const QJsonValue& answer) {
                         if (generation != _generation)
                             return;
                         const bool ok = Ok(status);
                         if (!done)
                             return;
                         done(ok, ok ? QString::number(answer.toObject().value("bytes").toInteger())
                                     : ErrorText(status, answer));
                     });
}

/// endregion </Actions>

/// region <Marks>

void Session::RefreshMarks()
{
    if (!Attached())
        return;
    if (_marksInFlight)
    {
        _marksAgain = true;
        return;
    }
    _marksInFlight = true;
    const quint64 generation = _generation;
    _connection.Call("GET", Route("ttd/bookmarks"), QJsonValue(), [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation)
            return;
        _marksInFlight = false;
        if (Ok(status))
        {
            _marks = ParseMarks(body);
            Mark(kMarksChange);
        }
        if (_marksAgain)
        {
            _marksAgain = false;
            RefreshMarks();
        }
    });
}

void Session::RefreshInputs()
{
    if (!Attached())
        return;
    _inputsBranch = _position.branchId;
    _inputsEnd = _position.end;
    if (_inputsInFlight)
    {
        _inputsAgain = true;
        return;
    }
    _inputsInFlight = true;
    const quint64 generation = _generation;
    const QString path = Route(QStringLiteral("ttd/inputs?limit=%1&kinds=%2")
                                   .arg(kInputsLimit)
                                   .arg(QString::fromLatin1(QUrl::toPercentEncoding(QString::fromLatin1(kHoldKinds)))));
    _connection.Call("GET", path, QJsonValue(), [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation)
            return;
        _inputsInFlight = false;
        if (Ok(status))
        {
            _inputSpans = ParseInputSpans(body);
            _inputsCut = body.toObject().value("more_spans").toBool();
            Mark(kInputsChange);
        }
        else if (status == 404 && !_inputSpans.isEmpty())
        {
            _inputSpans.clear();  // no history (any more)
            _inputsCut = false;
            Mark(kInputsChange);
        }
        if (_inputsAgain)
        {
            _inputsAgain = false;
            RefreshInputs();
        }
    });
}

void Session::RefreshBarriers()
{
    if (!Attached())
        return;
    if (_barriersInFlight)
    {
        _barriersAgain = true;
        return;
    }
    _barriersInFlight = true;
    const quint64 generation = _generation;
    _connection.Call("GET", Route("ttd/markers"), QJsonValue(), [this, generation](int status, const QJsonValue& body) {
        if (generation != _generation)
            return;
        _barriersInFlight = false;
        if (Ok(status))
        {
            QVector<Barrier> list = ParseBarriers(body);
            if (list.size() != _barriers.size() ||
                !std::equal(list.begin(), list.end(), _barriers.begin(), [](const Barrier& a, const Barrier& b) {
                    return a.frame == b.frame && a.tinframe == b.tinframe && a.kind == b.kind && a.reason == b.reason;
                }))
            {
                _barriers = std::move(list);
                Mark(kBarriersChange);
            }
        }
        else if (status == 404 && !_barriers.isEmpty())
        {
            _barriers.clear();  // no history (any more)
            Mark(kBarriersChange);
        }
        if (_barriersAgain)
        {
            _barriersAgain = false;
            RefreshBarriers();
        }
    });
}

int Session::BranchHolding(qint64 frame) const
{
    // Up the viewed lineage from the cursor's branch to the first branch that forked at or before the frame
    int id = _position.branchId >= 0 ? _position.branchId : 0;
    for (const Branch& b : _branches)
        if (b.active && _position.branchId < 0)
            id = b.id;
    for (int guard = 0; guard < 4096; ++guard)
    {
        const auto it = std::find_if(_branches.begin(), _branches.end(), [id](const Branch& b) { return b.id == id; });
        if (it == _branches.end() || it->parent < 0 || frame >= it->forkFrame)
            return id;
        id = it->parent;
    }
    return id;
}

int Session::MarkAt(qint64 frame, int branch) const
{
    for (int i = 0; i < _marks.size(); ++i)
        if (_marks[i].frame == frame && _marks[i].branch == branch)
            return i;
    return -1;
}

void Session::ToggleMarkHere()
{
    if (!Attached() || !_position.valid || !_position.history)
        return;
    const int at = MarkAt(_position.frame, BranchHolding(_position.frame));
    if (at >= 0)
        DeleteMark(_marks[at].label);
    else
        AddMarkHere();
}

void Session::AddMarkHere()
{
    if (!Attached() || !_position.valid || !_position.history)
        return;
    if (MarkAt(_position.frame, BranchHolding(_position.frame)) >= 0)
        return;
    const QJsonObject body{{"label", NextMarkLabel(_marks)},
                           {"frame", _position.frame},
                           {"tinframe", _position.tinframe},
                           {"context", false}};
    _connection.Call("POST", Route("ttd/bookmarks"), body, [this](int status, const QJsonValue& reply) {
        SetError(Ok(status) ? QString() : ErrorText(status, reply));
        RefreshMarks();
    });
}

void Session::DeleteMark(const QString& label)
{
    if (!Attached())
        return;
    const QString path = Route(QStringLiteral("ttd/bookmarks/") + QString::fromLatin1(QUrl::toPercentEncoding(label)));
    _connection.Call("DELETE", path, QJsonValue(), [this](int status, const QJsonValue& reply) {
        SetError(Ok(status) ? QString() : ErrorText(status, reply));
        RefreshMarks();
    });
}

void Session::EditMark(const QString& label, const QJsonObject& body)
{
    if (!Attached())
        return;
    const QString path = Route(QStringLiteral("ttd/bookmarks/") + QString::fromLatin1(QUrl::toPercentEncoding(label)));
    _connection.Call("PUT", path, body, [this](int status, const QJsonValue& reply) {
        SetError(Ok(status) ? QString() : ErrorText(status, reply));
        RefreshMarks();
    });
}

void Session::RenameMark(const QString& label, const QString& name)
{
    if (!name.isEmpty() && name != label)
        EditMark(label, QJsonObject{{"rename", name}});
}

void Session::SetMarkColor(const QString& label, int color)
{
    EditMark(label, QJsonObject{{"color", color}});
}

void Session::SetMarkTags(const QString& label, const QStringList& tags)
{
    EditMark(label, QJsonObject{{"tags", tags.isEmpty() ? QJsonValue(QStringLiteral("")) : QJsonValue(QJsonArray::fromStringList(tags))}});
}

/// endregion </Marks>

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
    // The machine at (F, t) inside frame F shows the last frame it finished, F - 1 (a seek to F's end lands at
    // F + 1's start): the emulator's window presents that one, the studio asks for the same
    const qint64 frame = _position.frame - 1;
    auto done = [this, generation, frame](const QImage& image) {
        if (generation != _generation)
            return;
        _pictureInFlight = false;
        if (!image.isNull())
        {
            _rawPicture = image;
            _picture = Cropped(image);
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
    // Playing 1x (also between a click's seek and its resume): the live picture too, screen-at would park the machine
    // just resumed. Recording: the live picture whatever the run state says (its topic may come after the position
    // moved; a screen-at would pause the recording, A2)
    if (_running || _playing || Recording() || !_position.history || frame < _position.first)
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
