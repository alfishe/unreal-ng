// One attached emulator instance: the TTD cursor, the branch table, the machine's run state and the Program picture.
// Every view observes it; every user action is one or a few WebAPI calls. Reads never wait: calls are asynchronous,
// and the ones that follow the mouse or the clock (seek, the picture) keep one in flight, the newest target winning.
#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include "model/branches.h"

namespace studio
{

class Connection;

struct Position
{
    bool valid = false;
    qint64 frame = 0;
    qint64 tinframe = 0;
    qint64 first = 0;
    qint64 end = 0;
    QString state;     // idle / recording / detached / ...
    bool history = false;
    bool paused = true;
    double fps = 50.0;
    int branchId = -1;
    QString branchName;
    int branchCount = 1;
};

class Session : public QObject
{
    Q_OBJECT

public:
    explicit Session(Connection& connection, QObject* parent = nullptr);

    /// The instance to attach to ("" = the first the emulator lists); attaches when the connection opens
    void SetPreferredInstance(const QString& instance);
    [[nodiscard]] QString Instance() const
    {
        return _instance;
    }
    [[nodiscard]] QString InstanceLabel() const
    {
        return _instanceLabel;
    }
    [[nodiscard]] bool Attached() const
    {
        return !_instance.isEmpty();
    }
    [[nodiscard]] const Position& GetPosition() const
    {
        return _position;
    }
    [[nodiscard]] const QVector<Branch>& Branches() const
    {
        return _branches;
    }
    [[nodiscard]] const QVector<Lane>& Lanes() const
    {
        return _lanes;
    }
    [[nodiscard]] int BranchRevision() const
    {
        return _branchRevision;
    }
    [[nodiscard]] bool MachineRunning() const
    {
        return _running;
    }
    /// The frame the cursor is heading to (a seek in flight or queued), else the cursor
    [[nodiscard]] qint64 TargetFrame() const;
    /// Shuttle speed: 0 stopped, negative backward (frames of history per frame of wall clock at the machine's fps)
    [[nodiscard]] int Speed() const
    {
        return _speed;
    }
    [[nodiscard]] const QImage& Picture() const
    {
        return _picture;
    }
    [[nodiscard]] qint64 PictureFrame() const
    {
        return _pictureFrame;
    }
    [[nodiscard]] QString LastError() const
    {
        return _lastError;
    }

    // Actions
    void Seek(qint64 frame);
    void Step(int frames);
    void ToStart();
    void ToEnd();
    /// Plays the history at the speed (0 stops); at a live, paused end, a forward play resumes the machine
    void SetSpeed(int speed);
    void TogglePlay();
    void Pause();
    /// Records: a paused recording continues from the cursor (POST /ttd/resume; in the past that forks), without one
    /// a recording starts (POST /ttd/start); while recording nothing changes
    void Record();
    [[nodiscard]] bool Recording() const
    {
        return _position.valid && _position.state == QLatin1String("recording");
    }
    /// Switches to the branch, then seeks to the frame on it (-1: where the switch arrives)
    void SwitchBranch(int branchId, qint64 frame = -1);

    /// What a `changed` carries (bits)
    enum Change : unsigned
    {
        kAttachedChange = 1u << 0,
        kPositionChange = 1u << 1,
        kBranchesChange = 1u << 2,
        kRunStateChange = 1u << 3,
        kSpeedChange = 1u << 4,
        kPictureChange = 1u << 5,
        kErrorChange = 1u << 6,
        kConnectionChange = 1u << 7,  // the socket opened or closed
    };
    /// The UI clock: at most one `changed` per tick
    static constexpr int kCommitMs = 16;

signals:
    /// One UI transaction: every change since the last one (Change bits), on the UI clock. Widgets repaint from it
    /// only, so a burst of topics, replies and pictures lands on screen together, once per tick
    void changed(unsigned changes);

private:
    void OnOpen(bool open);
    void OnTopic(const QString& topic, const QString& instance, const QJsonValue& value);
    void ListInstances();
    void Attach(const QString& instance, const QString& label);
    void Detach();
    void RefreshBranches();
    /// Notes a change for the next UI tick
    void Mark(unsigned changes);
    void Commit();
    /// Adds the trunk when the emulator lists no branch yet (no fork so far); true when it did
    bool EnsureTrunk();
    void ApplyPosition(const QJsonValue& value);
    void SendSeek();
    void OnPlayTick();
    void RequestPicture();
    void SetError(const QString& error);
    QString Route(const QString& tail) const;

    Connection& _connection;
    QString _preferred;
    QString _instance;
    QString _instanceLabel;
    Position _position;
    QVector<Branch> _branches;
    QVector<Lane> _lanes;
    int _branchRevision = -1;
    bool _branchesInFlight = false;
    bool _branchesAgain = false;
    bool _running = false;

    // Seek: one in flight, the newest target queued
    bool _seekInFlight = false;
    qint64 _seekTarget = -1;   // queued, -1 none
    qint64 _seekSent = -1;

    // Shuttle
    int _speed = 0;
    QTimer _playTimer;
    QTimer _commitTimer;
    unsigned _dirty = 0;
    QElapsedTimer _playClock;
    qint64 _playAnchor = 0;

    // Picture: one in flight, again when the cursor moved meanwhile
    bool _pictureInFlight = false;
    bool _pictureAgain = false;
    QImage _picture;
    qint64 _pictureFrame = -1;

    QString _lastError;
    quint64 _generation = 0;  // bumps on every attach: replies of an older instance are dropped
};

}  // namespace studio
