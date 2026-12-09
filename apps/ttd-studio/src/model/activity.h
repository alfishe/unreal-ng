// What the frames of the active lineage did, from the emulator's `timeline` verb (GET /ttd/timeline): the phases of
// the whole lineage (the Phases block) and the overview buckets of the visible window (the Counters block, README
// §7.5). One call in flight; nothing is asked while a block that needs it is hidden, nor while recording (the verb
// parks a live recording for its call).
#pragma once

#include <QHash>
#include <QJsonValue>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVector>

namespace studio
{

class Connection;
class Session;

/// A phase or a bucket: its frames (both inclusive), its regime tags and its facts by counter id
struct Facts
{
    qint64 from = 0;
    qint64 to = 0;
    QStringList tags;
    QHash<QString, double> values;  // "out", "in", "ram_pieces", ... and "out:<device>", "in:<device>"
};

/// One answer of the verb
struct TimelineAnswer
{
    QVector<Facts> phases;
    QVector<Facts> buckets;
    QStringList devices;  // the port map's device names, as the answer's devices[] lists them
    QStringList missing;  // facts the session cannot give: "ports", "coverage", "writes", "screen", "halt"
    qint64 from = -1;     // the window answered
    qint64 to = -1;
};
[[nodiscard]] TimelineAnswer ParseTimeline(const QJsonValue& body);

/// A counter the Counters block can draw
struct CounterDef
{
    QString id;
    QString label;
    QString fact;   // the missing[] fact that empties it ("" none)
    QString title;  // the full name for menus and tooltips (the device's own name in full)
};
/// Short row labels for the port map's device names, one per name: the "(...)" detail dropped, "A / B / C" as "A"
/// plus the last word of "C"; a label two devices would share stays the full name
[[nodiscard]] QStringList ShortDeviceNames(const QStringList& devices);
/// The fixed counters, then OUT and IN per device of the port map
[[nodiscard]] QVector<CounterDef> CounterCatalog(const QStringList& devices);
/// The set shown until the user picks one: OUT per device used in the buckets, RAM pieces changed, screen frames
[[nodiscard]] QStringList DefaultCounters(const TimelineAnswer& answer);
/// A counter's row label ("" for an id not in the catalog); full: the menu's and the tooltip's name
[[nodiscard]] QString CounterLabel(const QString& id, const QStringList& devices, bool full = false);
/// Why a counter has no numbers in that answer ("" when it has them)
[[nodiscard]] QString CounterMissing(const QString& id, const TimelineAnswer& answer);

class Activity : public QObject
{
    Q_OBJECT

public:
    Activity(Session& session, Connection& connection, QObject* parent = nullptr);

    /// The Phases block is shown: the lineage's phases are read (once per lineage)
    void WantPhases(bool want);
    /// The Counters block is shown over that window (frames, inclusive) at about that many columns; columns <= 0:
    /// hidden, nothing asked. The call goes once the window has been still for kSettleMs
    void WantBuckets(qint64 from, qint64 to, int columns);

    [[nodiscard]] const TimelineAnswer& PhaseAnswer() const
    {
        return _phases;
    }
    [[nodiscard]] const TimelineAnswer& BucketAnswer() const
    {
        return _buckets;
    }
    /// DefaultCounters of the bucket answer, worked out once per answer (the timeline asks for it on every paint)
    [[nodiscard]] const QStringList& DefaultCounterIds() const
    {
        return _defaultCounters;
    }
    /// Why nothing is asked now ("" when calls may go)
    [[nodiscard]] QString Waiting() const;
    /// A call is out or a window waits to settle
    [[nodiscard]] bool Busy() const
    {
        return _inFlight || _settle.isActive();
    }
    /// timeline calls sent so far
    [[nodiscard]] int Requests() const
    {
        return _requests;
    }

    static constexpr int kSettleMs = 150;
    static constexpr int kMaxBuckets = 500;  // the verb's limit

signals:
    void changed();

private:
    [[nodiscard]] QString LineageKey() const;
    void OnSessionChanged(unsigned changes);
    void Pump();

    Session& _session;
    Connection& _connection;
    TimelineAnswer _phases;
    TimelineAnswer _buckets;
    QStringList _defaultCounters{DefaultCounters({})};
    QString _phasesKey;   // the lineage the phases belong to ("" none)
    QString _bucketsKey;  // the lineage the buckets belong to
    QString _lineage;     // the lineage now
    bool _wantPhases = false;
    qint64 _wantFrom = -1;
    qint64 _wantTo = -1;
    int _wantColumns = 0;
    qint64 _askedFrom = -1;  // the window last asked (or answered) for the lineage in _bucketsKey
    qint64 _askedTo = -1;
    int _askedColumns = 0;
    bool _inFlight = false;
    quint64 _generation = 0;  // the session's attach the call in flight belongs to (another attach drops it)
    int _requests = 0;
    QTimer _settle;
};

}  // namespace studio
