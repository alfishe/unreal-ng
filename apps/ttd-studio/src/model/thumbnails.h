// Past frames' pictures for the filmstrip (its hover card enlarges them): POST /ttd/screen-at, one call in flight, the
// frames the strip wants in the order it asks (coarse first, nearest the pointer first). A bounded cache keyed by the branch that holds the frame (siblings share the frames before their fork).
//
// screen-at replays the frame: it holds the machine 40-50 ms and would pause a recording. So it is asked only while the
// machine stands still in its history and no recording runs (owner, 2026-12-03 and 2026-12-04: the machine first);
// meanwhile the cells the playhead passes fill from the Program picture, the next page is asked ahead while it stands.
#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPair>
#include <QRect>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

namespace studio
{

class Connection;
class Session;

/// One thumbnail place of the filmstrip: the frame it shows and its x span in the strip (0 = the strip's left edge)
struct FilmSlot
{
    qint64 frame = 0;
    double x0 = 0;
    double x1 = 0;
    qint64 index = 0;  // the slot's number counted from frame 0
};

/// The strip's cells for a view (its first frame at the left edge, its zoom, its width in px) and a slot width; only
/// cells whose frame is in first..last
QVector<FilmSlot> FilmSlots(double viewStart, double framesPerPx, double width, double slotPx, qint64 first, qint64 last);
/// The cells' frames in the order to ask for them: coarse first, then the nearest the focus (an x in the strip)
QVector<qint64> FilmOrder(const QVector<FilmSlot>& cells, double focusX);

class Thumbnails : public QObject
{
    Q_OBJECT

public:
    Thumbnails(Session& session, Connection& connection, QObject* parent = nullptr);

    /// The height a thumbnail is kept at (device pixels: a 2x screen draws it 1:1 in a 48 px band)
    static constexpr int kHeight = 96;
    /// The most thumbnails kept (about 45 KB each); the least recently used go first
    static constexpr int kCapacity = 1200;
    /// A refusal of the moment (run control held by another client, the link down): calls wait this long
    static constexpr int kRetryMs = 1000;
    /// The Program picture fills a wanted cell this many frames away at most (a live picture lands a frame or two
    /// off the cell's own)
    static constexpr qint64 kHarvestFrames = 2;

    /// The frames the strip shows, the most wanted first; replaces the last list (frames already cached are skipped)
    void Want(const QVector<qint64>& frames);

    /// The thumbnail of the frame on the active lineage (null: not here yet)
    [[nodiscard]] QImage Thumb(qint64 frame) const;
    /// Why nothing is asked now ("" when calls may go): recording, playing, ...
    [[nodiscard]] QString Waiting() const;
    /// A call is out, or a wanted frame is neither cached nor refused yet (it may wait: Waiting says why)
    [[nodiscard]] bool Busy() const;
    /// screen-at calls sent so far
    [[nodiscard]] int Requests() const
    {
        return _requests;
    }
    [[nodiscard]] int Cached() const
    {
        return static_cast<int>(_cache.size());
    }
    /// The last refusal screen-at answered ("" none since the last picture)
    [[nodiscard]] QString LastError() const
    {
        return _lastError;
    }

signals:
    /// A thumbnail arrived, a call was refused, or the cache was dropped
    void changed();

private:
    using Key = QPair<QString, qint64>;  // the holding branch's guid (or id), the frame
    struct Entry
    {
        QImage thumb;
        quint64 used = 0;
    };

    [[nodiscard]] Key KeyOf(qint64 frame) const;
    [[nodiscard]] bool InRange(qint64 frame) const;
    void Pump();
    void Harvest();
    void Store(const Key& key, const QImage& thumb);
    void Clear();
    /// Follows the session's attach: true when it changed (everything dropped)
    bool Sync();
    void OnSessionChanged(unsigned changes);

    Session& _session;
    Connection& _connection;
    QHash<Key, Entry> _cache;
    QSet<Key> _failed;  // frames screen-at refused (a barrier, past the end): not asked again until the history changes
    QVector<qint64> _wanted;
    bool _inFlight = false;
    quint64 _clock = 0;
    quint64 _generation = 0;  // the session's, to drop answers of an older attach
    QRect _crop;              // the viewport the cached thumbnails were cut to
    int _requests = 0;
    QString _lastError;
    QTimer _retry;
};

}  // namespace studio
