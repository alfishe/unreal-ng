// Find: when did it happen (README §7.2). A search of the active lineage with the emulator's `find-event` verb
// (GET /ttd/find-event): the next hit after the playhead, the one before it, or every hit. The lineage is walked in
// windows of kWindowFrames, one call in flight, the window after the playhead first; Stop ends the walk after the
// window in flight (a find-event call cannot be cancelled, so the windows stay short). While the machine records and
// runs nothing is asked: the verb would pause the recording, so the search waits for a pause ("pause to search").
#pragma once

#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrlQuery>
#include <QVector>

namespace studio
{

class Connection;
class Session;

/// What to look for: a kind and its fields, as the verb takes them (README §7.2)
struct FindQuery
{
    QString kind = QStringLiteral("mem");     // mem, exec, port, border, key, screen
    QString addr;                             // mem / exec: an address (#5C78, $5C78, 0x5C78, 23672)
    QString addrTo;                           // exec: the range's end ("" one address)
    QString page;                             // mem / exec: a physical page (0..255 or rom), the address's offset in
                                              // its 16 KB; "" the page mapped at the address at each moment
    QString cond = QStringLiteral("changed"); // mem: changed increased decreased equals becomes differs bit_set
                                              // bit_clear; screen: change cleared
    QString value;                            // mem: V of equals / becomes / differs; port: the value; border: a colour
    int bit = 0;                              // mem: bit_set / bit_clear
    bool word = false;                        // mem: two bytes
    bool exact = false;                       // mem: every write, not frame-start values
    QString dir = QStringLiteral("out");      // port: in / out
    QString port;                             // port: the port
    QString portMask;                         // port: its mask ("" all bits)
    QString key;                              // key: a key name ("" any)
    bool pressed = true;                      // key: pressed (false: released)
    int minChanged = 50;                      // screen: at least that many percent changed

    /// The verb's parameters for the query (no window, order or limit); empty with `error` set when a field is bad
    [[nodiscard]] QUrlQuery Params(QString* error = nullptr) const;
    /// One line for the bar's history and the status: "mem #5C78 becomes 0"
    [[nodiscard]] QString Describe() const;
    bool operator==(const FindQuery& other) const;
};

/// A number as typed: #hex, $hex, 0xhex, or decimal; false when it is none
[[nodiscard]] bool ParseNumber(const QString& text, qint64& value);

/// One hit of the verb (frame:T, the instruction, the values)
struct FoundHit
{
    qint64 frame = 0;
    qint64 tinframe = 0;
    int pc = -1;           // -1: not known (a key, a screen change)
    QString codePage;      // "5", "rom" ("" with no pc)
    QString text;          // the instruction
    int before = -1;       // -1: no values
    int after = -1;
    bool device = false;   // something other than the CPU wrote it
    QString why;

    [[nodiscard]] bool SameMoment(const FoundHit& other) const
    {
        return frame == other.frame && tinframe == other.tinframe && pc == other.pc;
    }
};
/// The hits of an answer, oldest first
[[nodiscard]] QVector<FoundHit> ParseHits(const QJsonValue& body);

class Finder : public QObject
{
    Q_OBJECT

public:
    Finder(Session& session, Connection& connection, QObject* parent = nullptr);

    enum class Mode
    {
        Next,      // the first hit after the playhead
        Previous,  // the last hit before it
        All,       // every hit of the lineage
    };
    /// Starts a search (a new query drops the old hits; the same query keeps them). Next / Previous move the playhead
    /// to the hit they find
    void Find(const FindQuery& query, Mode mode);
    /// Ends the walk after the window in flight (Esc)
    void Stop();
    /// Drops the hits and the query (the bar closed)
    void Clear();

    [[nodiscard]] const QVector<FoundHit>& Hits() const
    {
        return _hits;
    }
    /// The selected hit (index into Hits), -1 none
    [[nodiscard]] int Selected() const
    {
        return _selected;
    }
    /// Selects a hit and moves the playhead to its moment
    void Select(int index);
    [[nodiscard]] const FindQuery& Query() const
    {
        return _query;
    }
    [[nodiscard]] bool HasQuery() const
    {
        return _hasQuery;
    }
    /// A walk is on (a call out, or waiting for a pause)
    [[nodiscard]] bool Busy() const
    {
        return _active;
    }
    /// Waiting for the machine to stop: the verb would pause a live recording
    [[nodiscard]] bool WaitingForPause() const;
    /// What the bar says: the progress, the result, an error ("" nothing to say)
    [[nodiscard]] QString Status() const
    {
        return _status;
    }
    /// The frames the walk has covered so far, of the lineage's (for the bar's progress), 0..1
    [[nodiscard]] double Progress() const;
    /// The last ten distinct queries, newest first
    [[nodiscard]] const QVector<FindQuery>& History() const
    {
        return _history;
    }
    /// find-event calls sent so far
    [[nodiscard]] int Requests() const
    {
        return _requests;
    }

    static constexpr qint64 kWindowFrames = 3000;
    static constexpr int kLimit = 100;  // the verb's most hits per call
    static constexpr int kHistory = 10;

signals:
    void changed();

private:
    [[nodiscard]] QString LineageKey() const;
    void OnSessionChanged(unsigned changes);
    /// Sends the next window's call when one may go
    void Pump();
    /// A window's answer: its hits merged, the walk goes on or ends
    void OnWindow(int status, const QJsonValue& body, qint64 from, qint64 to);
    /// Adds hits, kept sorted and without duplicates
    void Merge(const QVector<FoundHit>& hits);
    void Finish(const QString& status);
    void Remember(const FindQuery& query);
    [[nodiscard]] int FirstAfter(qint64 frame, qint64 tinframe) const;
    [[nodiscard]] int LastBefore(qint64 frame, qint64 tinframe) const;

    Session& _session;
    Connection& _connection;
    FindQuery _query;
    bool _hasQuery = false;
    QUrlQuery _params;
    Mode _mode = Mode::Next;
    QVector<FoundHit> _hits;
    int _selected = -1;
    QString _lineage;        // the lineage the hits belong to
    bool _active = false;    // a walk is on
    bool _inFlight = false;
    bool _stopAfter = false;
    bool _complete = false;  // a whole walk of the lineage (All) ended: every hit is known
    // The walk: the moment it starts from, the next window, what is covered
    qint64 _fromFrame = 0;   // the playhead's moment at the start
    qint64 _fromTin = 0;
    qint64 _first = 0;       // the lineage's frames
    qint64 _last = 0;
    qint64 _next = 0;        // Next / All: the next window's first frame; Previous: its last
    bool _wrapped = false;   // All: past the end, from the first frame to the start point
    qint64 _covered = 0;     // frames scanned
    quint64 _generation = 0; // the walk the call in flight belongs to
    QString _status;
    QVector<FindQuery> _history;
    int _requests = 0;
};

}  // namespace studio
