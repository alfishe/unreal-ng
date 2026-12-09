// Watch tracks (README §7.4): the session's watch list (the emulator keeps it with the recording, G5: GET / POST /
// PATCH / DELETE /ttd/watches, the ttd.watches topic's revision says when to read it again) and each variable's
// values over the active lineage (POST /ttd/memory-series, changes_only: one row per frame where a watched range
// changed, the value at the frame's start; all the watches in one call, its pages followed by next_from_frame).
// The values are read again as the input track is: another branch, a branch-table change, a recording that pauses or
// ends, every kEveryFrames of growth while recording, a list change.
#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QVector>

namespace studio
{

class Connection;
class Session;

/// One entry of the list, as the emulator gives it
struct WatchDef
{
    QString name;
    QString space = QStringLiteral("cpu");   // cpu, or a memory's name
    int address = 0;                         // cpu: the Z80 address; a memory: the offset (in the page)
    int page = -1;                           // a paged memory's page, -1 none
    int size = 1;                            // 1 or 2 (little endian)
    bool isSigned = false;
    QString format = QStringLiteral("dec");  // dec, hex, bin
    QString view = QStringLiteral("values"); // values, graph
    QString range;                           // the memory-series range: "cpu:0x5C3A:1"

    /// The fields the emulator takes (POST /ttd/watches, a PUT entry)
    [[nodiscard]] QJsonObject ToJson() const;
    /// Where it is: "#5C3A", "ram7 #1800"
    [[nodiscard]] QString Where() const;
    /// The value as the watch shows it (its sign, size and format): "3", "-1", "#1F", "%00011111"
    [[nodiscard]] QString Text(qint64 value) const;
    /// The raw little-endian bytes as the value (signed when it is)
    [[nodiscard]] qint64 Value(int lo, int hi) const;
    bool operator==(const WatchDef& other) const;
};

/// A label of the emulator's symbol table (GET /labels): what the add form completes the address field from
struct WatchLabel
{
    QString name;
    int address = 0;  // the Z80 address
};
/// The labels of a GET /labels answer, by name
[[nodiscard]] QVector<WatchLabel> ParseLabels(const QJsonValue& body);
/// The label named so (exactly, else ignoring case), nullptr none
[[nodiscard]] const WatchLabel* FindLabel(const QVector<WatchLabel>& labels, const QString& name);
/// The label at the address (the first by name), nullptr none
[[nodiscard]] const WatchLabel* LabelAt(const QVector<WatchLabel>& labels, int address);

/// The list of an answer ({watches: [...]})
[[nodiscard]] QVector<WatchDef> ParseWatches(const QJsonValue& body);
/// The fields an update sends to turn `from` into `to` (PATCH /ttd/watches/{name}): new_name when renamed, the rest
/// as they differ
[[nodiscard]] QJsonObject WatchChanges(const WatchDef& from, const WatchDef& to);

/// A watch's values over the lineage: from frames[i] on it is values[i] (the first row: the first frame read)
struct WatchSeries
{
    QVector<qint64> frames;
    QVector<qint64> values;
    qint64 min = 0;
    qint64 max = 0;

    /// The value at the frame's start; false before the first row
    [[nodiscard]] bool At(qint64 frame, qint64& value) const;
    /// The index of the run holding the frame (-1 before the first)
    [[nodiscard]] int RunAt(qint64 frame) const;
};

class Watches : public QObject
{
    Q_OBJECT

public:
    Watches(Session& session, Connection& connection, QObject* parent = nullptr);

    [[nodiscard]] const QVector<WatchDef>& List() const
    {
        return _list;
    }
    /// One per watch of List(), filled as the answers come (empty until then)
    [[nodiscard]] const QVector<WatchSeries>& Series() const
    {
        return _series;
    }
    /// The values were read up to this frame (-1: not read)
    [[nodiscard]] qint64 ReadTo() const
    {
        return _readTo;
    }
    /// More rows than kMaxPages pages carry: the tracks end where the reading stopped
    [[nodiscard]] bool Cut() const
    {
        return _cut;
    }
    [[nodiscard]] bool Busy() const
    {
        return _seriesInFlight;
    }
    /// The last refusal of an edit or a read ("" none)
    [[nodiscard]] QString Error() const
    {
        return _error;
    }
    [[nodiscard]] int Find(const QString& name) const;
    /// The value of watch i at the frame's start (false: not read there)
    [[nodiscard]] bool ValueAt(int i, qint64 frame, qint64& value) const;
    /// Whether a view shows the values (the timeline's Watches block drawn and open); off: no series reads, the
    /// reasons kept for when it comes back. On by default (a model without a view reads as before)
    void SetWanted(bool wanted);
    [[nodiscard]] bool Wanted() const
    {
        return _wanted;
    }
    /// How many series calls were made (tests)
    [[nodiscard]] int Requests() const
    {
        return _requests;
    }

    /// The emulator's labels (read by ReadLabels, kept until the next read or a detach)
    [[nodiscard]] const QVector<WatchLabel>& Labels() const
    {
        return _labels;
    }
    /// Reads the labels again (GET /labels); labelsChanged when they come
    void ReadLabels();

    // Edits go to the emulator; the list comes back with the answer (and to every other client by the topic)
    void Add(const WatchDef& watch, int position = -1);
    /// Changes the named watch: the fields of `changes` ({new_name, address, space, page, size, signed, format, view})
    void Update(const QString& name, const QJsonObject& changes);
    void Remove(const QString& name);
    void Move(const QString& name, int position);

    static constexpr int kMaxWatches = 16;  // the emulator's limit: one memory-series call
    static constexpr qint64 kEveryFrames = 50;
    static constexpr int kRowsPerPage = 20000;
    static constexpr int kMaxPages = 20;

signals:
    void changed();
    void labelsChanged();

private:
    void OnSessionChanged(unsigned changes);
    void OnTopic(const QString& topic, const QString& instance, const QJsonValue& value);
    void ReadList();
    void ApplyList(const QJsonValue& body);
    void ReadSeries();
    void ReadPage(qint64 from, int page);
    void OnPage(const QJsonValue& body, int page);
    void Edit(const QString& method, const QString& tail, const QJsonObject& body);
    void Clear();

    Session& _session;
    Connection& _connection;
    QVector<WatchDef> _list;
    QVector<WatchSeries> _series;
    qint64 _revision = -1;
    bool _listInFlight = false;
    bool _listAgain = false;

    // The values: one walk at a time, the newest reason winning (again after the walk in flight)
    quint64 _generation = 0;
    bool _seriesInFlight = false;
    bool _seriesAgain = false;
    qint64 _readTo = -1;
    bool _cut = false;
    qint64 _askedEnd = -1;        // the session end the values were last asked at
    int _askedBranch = -2;        // the branch they were asked for
    int _askedBranchRevision = -1;
    QString _askedState;
    int _requests = 0;
    bool _wanted = true;
    bool _stale = false;          // a read was due while unwanted
    QString _error;
    QVector<WatchLabel> _labels;
    bool _labelsInFlight = false;
};

}  // namespace studio
