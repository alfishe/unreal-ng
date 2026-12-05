// One attached emulator instance: the TTD cursor, the branch table, the machine's run state and the Program picture.
// Every view observes it; every user action is one or a few WebAPI calls. Reads never wait: calls are asynchronous,
// and the ones that follow the mouse or the clock (seek, the picture) keep one in flight, the newest target winning.
#pragma once

#include <functional>

#include <QElapsedTimer>
#include <QImage>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include "model/barriers.h"
#include "model/branches.h"
#include "model/inputs.h"
#include "model/marks.h"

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
    /// The marks (TTD bookmarks), time-sorted
    [[nodiscard]] const QVector<studio::Mark>& Marks() const
    {
        return _marks;
    }
    /// The input track: the holds of the active lineage (GET /ttd/inputs), read again when the lineage changes and,
    /// while recording, at most once per kInputsEveryFrames of growth
    [[nodiscard]] const QVector<InputSpan>& InputSpans() const
    {
        return _inputSpans;
    }
    /// More holds than one answer carries: the track shows the first ones
    [[nodiscard]] bool InputsCut() const
    {
        return _inputsCut;
    }
    /// The replay barriers of the active lineage (GET /ttd/markers), time-sorted; read again with the input track
    [[nodiscard]] const QVector<Barrier>& Barriers() const
    {
        return _barriers;
    }
    static constexpr qint64 kInputsEveryFrames = 50;
    static constexpr int kInputsLimit = 100000;
    /// The branch of the viewed lineage that holds the frame (the branch a mark there goes on)
    [[nodiscard]] int BranchHolding(qint64 frame) const;
    /// The mark on that branch at that frame (index into Marks), -1 none
    [[nodiscard]] int MarkAt(qint64 frame, int branch) const;
    [[nodiscard]] bool MachineRunning() const
    {
        return _running;
    }
    /// The 1x play is on: the studio's mode, kept across seeks, clicks and branch switches while the machine stops
    /// for them; off on pause, another speed, the machine stopping by itself
    [[nodiscard]] bool Playing() const
    {
        return _playing;
    }
    /// The frame the cursor is heading to (a seek in flight or queued), else the cursor
    [[nodiscard]] qint64 TargetFrame() const;
    /// Shuttle speed: 0 stopped, negative backward (frames of history per frame of wall clock at the machine's fps)
    [[nodiscard]] int Speed() const
    {
        return _speed;
    }
    /// The rate play goes at (the shuttle's choice, 1x at first): kept while stopped, set by every non-zero speed
    [[nodiscard]] int Rate() const
    {
        return _rate;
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
    /// Bumps on every attach and detach: an answer asked for under an older one is dropped
    [[nodiscard]] quint64 Generation() const
    {
        return _generation;
    }
    /// A route of the attached instance: /api/v1/emulator/<id>/<tail>
    [[nodiscard]] QString Route(const QString& tail) const;
    /// The picture cut to the window's overscan viewport (video.viewport), as the emulator's window shows it
    [[nodiscard]] QImage Cropped(const QImage& image) const;
    /// The viewport's rectangle in the frame (null: none known): a change re-cuts every picture
    [[nodiscard]] QRect ViewCrop() const
    {
        return _viewCrop;
    }
    /// The PNG of a picture answer ({data: base64}); null when it is not one
    static QImage DecodePicture(const QJsonValue& body);
    /// The frame range of the active branch's lineage whose pictures screen-at gives: the history's first frame to
    /// the last frame that ended on the active branch; false without a history
    [[nodiscard]] bool PastFrames(qint64& first, qint64& last) const;

    // Actions
    void Seek(qint64 frame);
    /// Seek to a moment inside a frame (a Found hit, a Why link): the frame and its T-state
    void SeekExact(qint64 frame, qint64 tinframe);
    /// The playhead to the frame, the mode kept (a click or a drag on the timeline): paused stays paused, playing
    /// plays on from there at the same speed (1x: the machine resumes once the seek lands)
    void MoveTo(qint64 frame);
    void Step(int frames);
    void ToStart();
    void ToEnd();
    /// Plays the history at the speed (0 stops); at a live, paused end, a forward play resumes the machine
    void SetSpeed(int speed);
    /// Space / the play button: playing forward, pause; else play forward (never backward)
    void TogglePlay();
    void Pause();
    /// Records: a paused recording continues from the cursor (POST /ttd/resume; in the past that forks), without one
    /// a recording starts (POST /ttd/start); while recording nothing changes
    void Record();
    [[nodiscard]] bool Recording() const
    {
        return _position.valid && _position.state == QLatin1String("recording");
    }
    /// Switches to the branch, then seeks to the frame on it (-1: where the switch arrives); then() runs once the
    /// switch is answered OK
    void SwitchBranch(int branchId, qint64 frame = -1, std::function<void()> then = {});
    /// Edits a branch's metadata (PATCH /ttd/branches/{id}: name, note, tags, pinned, color), then reads the tree again
    void UpdateBranch(int branchId, const QJsonObject& changes);
    void RenameBranch(int branchId, const QString& name);
    void SetBranchColor(int branchId, int color);
    void SetBranchTags(int branchId, const QStringList& tags);
    void SetBranchNote(int branchId, const QString& note);
    void SetBranchPinned(int branchId, bool pinned);
    /// The branch and every branch forked from it, directly or not (indexes into Branches(), the branch first)
    [[nodiscard]] QVector<int> Subtree(int branchId) const;
    /// Deletes a branch and its descendants, pinned ones too (the person confirmed): DELETE /ttd/branches/{id}. On
    /// the machine's lineage the machine first goes to the parent at the fork. The trunk (no parent) clears the whole
    /// history instead: the recording stops, POST /ttd/invalidate, and Record starts a new one
    void DeleteBranch(int branchId);
    /// A new branch at the playhead on the active lineage (POST /ttd/branches with frame and tinframe): the machine
    /// stands on it, empty until it records; an empty name lets the emulator pick one
    void CreateBranchHere(const QString& name);
    /// Back to the branch left last (POST /ttd/branches/switch {to: previous}); again walks the trail further back
    void SwitchBack();
    /// Prunes branches by a filter (POST /ttd/branches/prune: created_by, tag, name_prefix, max_length, pinned...):
    /// dryRun asks what would go. done(ok, answer) with the answer's body (would_delete / deleted, kept, text)
    void PruneBranches(const QJsonObject& filter, bool dryRun, std::function<void(bool, const QJsonObject&)> done);
    /// Writes the history to a .ttd file on the emulator's machine (POST /ttd/dump): lineage the active branch's
    /// lineage as one linear history, else every branch. done(ok, the error's text or the bytes written)
    void SaveHistory(const QString& path, bool lineage, std::function<void(bool, const QString&)> done);

    // Marks: a mark at the playhead goes on the branch holding that frame
    /// Adds a mark at the playhead, or removes the one there (the hotkey)
    void ToggleMarkHere();
    /// Adds a mark at the playhead when there is none
    void AddMarkHere();
    void DeleteMark(const QString& label);
    void RenameMark(const QString& label, const QString& name);
    /// -1 clears it
    void SetMarkColor(const QString& label, int color);
    void SetMarkTags(const QString& label, const QStringList& tags);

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
        kMarksChange = 1u << 8,
        kInputsChange = 1u << 9,
        kBarriersChange = 1u << 10,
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
    void ReadTrunkAlone();
    void RefreshMarks();
    void RefreshInputs();
    void RefreshBarriers();
    void EditMark(const QString& label, const QJsonObject& body);
    /// Notes a change for the next UI tick
    void Mark(unsigned changes);
    void Commit();
    /// Adds the trunk when the emulator lists no branch yet (no fork so far); true when it did
    bool EnsureTrunk();
    void ApplyPosition(const QJsonValue& value);
    void PlayRealtime();
    [[nodiscard]] bool MachineGoing() const;
    void HaltThen(std::function<void()> then);  // pause the machine, `then` once the pause is answered
    void StopPlaying();
    void SendSeek();
    void OnPlayTick();
    void RequestPicture();
    void SetError(const QString& error);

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
    QVector<studio::Mark> _marks;
    qint64 _markRevision = -1;
    bool _marksInFlight = false;
    bool _marksAgain = false;
    QVector<InputSpan> _inputSpans;
    bool _inputsCut = false;
    bool _inputsInFlight = false;
    bool _inputsAgain = false;
    qint64 _inputsEnd = -1;      // the session end the track was last asked at
    int _inputsBranch = -2;      // the active branch it was asked for (-2: never)
    QVector<Barrier> _barriers;
    bool _barriersInFlight = false;
    bool _barriersAgain = false;

    // Seek: one in flight, the newest target queued
    bool _seekInFlight = false;
    bool _pauseInFlight = false;
    bool _playing = false;     // the 1x play mode (Playing())
    bool _resumeSent = false;  // our resume went and no pause since: the machine goes even before run.state says so
    bool _resumeAnswered = false;  // that resume answered: the topic's next "running" is its own
    bool _resumeSeen = false;  // run.state said "running" since that resume: a later "paused" is a real stop  // a 1x play stopping for a seek: the seek goes when the pause is answered
    qint64 _seekTarget = -1;   // queued, -1 none
    qint64 _seekTargetTin = 0; // its T-state in the frame
    bool _playAfterSeek = false;  // 1x play asked off the history's line: the machine resumes once the seek lands
    qint64 _seekSent = -1;
    qint64 _seekSentTin = 0;

    // Shuttle
    int _speed = 0;
    int _rate = 1;
    QTimer _playTimer;
    QTimer _commitTimer;
    unsigned _dirty = 0;
    QElapsedTimer _playClock;
    qint64 _playAnchor = 0;

    // Picture: one in flight, again when the cursor moved meanwhile
    bool _pictureInFlight = false;
    bool _pictureAgain = false;
    QImage _picture;
    QImage _rawPicture;  // as it came: the whole frame; _picture is it cropped to the window's viewport
    QRect _viewCrop;     // the display's rectangle in the frame (video.viewport), null: none known
    QSize _frameSize;    // the frame it belongs to
    void ApplyViewport(const QJsonValue& value);
    qint64 _pictureFrame = -1;

    QString _lastError;
    quint64 _generation = 0;  // bumps on every attach: replies of an older instance are dropped
};

}  // namespace studio
