#include "model/thumbnails.h"

#include "model/session.h"
#include "net/connection.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace studio
{

Thumbnails::Thumbnails(Session& session, Connection& connection, QObject* parent)
    : QObject(parent), _session(session), _connection(connection)
{
    connect(&_session, &Session::changed, this, &Thumbnails::OnSessionChanged);
    _retry.setSingleShot(true);
    _retry.setInterval(kRetryMs);
    connect(&_retry, &QTimer::timeout, this, &Thumbnails::Pump);
}

QString Thumbnails::Waiting() const
{
    if (!_session.Attached())
        return QStringLiteral("not attached");
    const Position& pos = _session.GetPosition();
    if (!pos.valid || !pos.history)
        return QStringLiteral("no history");
    if (_session.Recording())
        return QStringLiteral("recording");
    // The machine running or playing comes first (owner, 2026-12-04): each screen-at holds the CPU for its replay,
    // 40-50 ms measured, a dropped frame in a 1x play each. Meanwhile the cells the playhead passes fill from the
    // Program picture (Harvest), the rest once it pauses. A seek on its way (a click's pause, seek and resume
    // included) goes first too
    if (_session.MachineRunning() || _session.Playing() || _session.Speed() != 0)
        return QStringLiteral("playing");
    if (_session.TargetFrame() != pos.frame)
        return QStringLiteral("seeking");
    if (_retry.isActive())
        return QStringLiteral("refused, asks again");
    return {};
}

Thumbnails::Key Thumbnails::KeyOf(qint64 frame) const
{
    // The branch of the active lineage that holds the frame: the frames before a fork are its parent's, shared by
    // every sibling
    const int holder = _session.BranchHolding(frame);
    for (const Branch& b : _session.Branches())
        if (b.id == holder)
            return {b.guid.isEmpty() ? QString::number(b.id) : b.guid, frame};
    return {QString::number(holder), frame};
}

bool Thumbnails::InRange(qint64 frame) const
{
    qint64 first = 0;
    qint64 last = -1;
    return _session.PastFrames(first, last) && frame >= first && frame <= last;
}

QImage Thumbnails::Thumb(qint64 frame) const
{
    const auto it = _cache.constFind(KeyOf(frame));
    return it == _cache.constEnd() ? QImage() : it->thumb;
}

void Thumbnails::Want(const QVector<qint64>& frames)
{
    Sync();
    _wanted = frames;
    Pump();
}

void Thumbnails::Store(const Key& key, const QImage& thumb)
{
    Entry& entry = _cache[key];
    entry.thumb = thumb;
    entry.used = ++_clock;
    if (_cache.size() <= kCapacity)
        return;
    // Over the bound: drop the least recently stored tenth in one pass
    QVector<quint64> ages;
    ages.reserve(static_cast<int>(_cache.size()));
    for (auto it = _cache.cbegin(); it != _cache.cend(); ++it)
        ages.append(it->used);
    const int drop = std::max(1, kCapacity / 10);
    std::nth_element(ages.begin(), ages.begin() + drop, ages.end());
    const quint64 cut = ages[drop];
    for (auto it = _cache.begin(); it != _cache.end();)
    {
        if (it->used < cut)
            it = _cache.erase(it);
        else
            ++it;
    }
}

void Thumbnails::Clear()
{
    _cache.clear();
    _failed.clear();
    emit changed();
}

bool Thumbnails::Sync()
{
    if (_session.Generation() == _generation)
        return false;
    // Another attach: nothing of the old instance holds (its answer in flight is dropped when it comes)
    _generation = _session.Generation();
    _inFlight = false;
    _wanted.clear();
    Clear();
    return true;
}

void Thumbnails::OnSessionChanged(unsigned changes)
{
    if (Sync())
        return;
    if (_session.ViewCrop() != _crop)
    {
        // The window's viewport changed: the thumbnails were cut to the old one
        _crop = _session.ViewCrop();
        Clear();
    }
    if (changes & Session::kBranchesChange)
        _failed.clear();  // a grown or new branch may hold frames refused before
    if (changes & Session::kPictureChange)
        Harvest();
    Pump();
}

void Thumbnails::Harvest()
{
    // The Program picture is a frame's picture too: while the machine plays (screen-at would hold it) the cells the
    // playhead passes fill from it, for free (the live picture costs the machine nothing)
    const qint64 frame = _session.PictureFrame();
    const QImage& picture = _session.Picture();
    if (frame < 0 || picture.isNull())
        return;
    QImage thumb;
    for (const qint64 f : _wanted)
    {
        if (std::abs(f - frame) > kHarvestFrames || !InRange(f))
            continue;
        const Key key = KeyOf(f);
        if (_cache.contains(key))
            continue;
        if (thumb.isNull())
            thumb = picture.scaledToHeight(kHeight, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
        Store(key, thumb);
        _failed.remove(key);
        emit changed();
    }
}

bool Thumbnails::Busy() const
{
    if (_inFlight || _retry.isActive())
        return true;
    return std::any_of(_wanted.begin(), _wanted.end(), [this](qint64 f) {
        const Key key = KeyOf(f);
        return !_cache.contains(key) && !_failed.contains(key) && InRange(f);
    });
}

void Thumbnails::Pump()
{
    if (_inFlight || !Waiting().isEmpty())
        return;
    qint64 frame = -1;
    for (const qint64 f : _wanted)
    {
        const Key key = KeyOf(f);
        if (!_cache.contains(key) && !_failed.contains(key) && InRange(f))
        {
            frame = f;
            break;
        }
    }
    if (frame < 0)
        return;
    _inFlight = true;
    ++_requests;
    const quint64 generation = _session.Generation();
    const Key key = KeyOf(frame);
    _connection.Call(
        QStringLiteral("POST"), _session.Route(QStringLiteral("ttd/screen-at")),
        QJsonObject{{"frame", frame}, {"format", "png"}},
        [this, generation, key, frame](int status, const QJsonValue& body) {
            if (generation != _session.Generation())
                return;
            _inFlight = false;
            const QImage image = status >= 200 && status < 300 ? Session::DecodePicture(body) : QImage();
            if (image.isNull())
            {
                // A frame screen-at cannot give (it has not ended, a barrier cuts it) is not asked again until the
                // history changes; a refusal of the moment (another client holds run control, the link dropped)
                // holds every call back for kRetryMs, then the same frames are asked again
                const QString message = body.toObject().value("message").toString();
                const bool forFrame = status == 400 || message.contains(QLatin1String("barrier"));
                if (forFrame)
                    _failed.insert(key);
                else
                    _retry.start();
                _lastError = QStringLiteral("F %1: %2").arg(frame).arg(
                    status == 0 ? QStringLiteral("not connected")
                                : (message.isEmpty() ? QStringLiteral("HTTP %1").arg(status) : message));
                emit changed();
            }
            else
            {
                _lastError.clear();
                Store(key, _session.Cropped(image)
                               .scaledToHeight(kHeight, Qt::SmoothTransformation)
                               .convertToFormat(QImage::Format_RGB32));
                emit changed();
            }
            Pump();
        });
}

QVector<FilmSlot> FilmSlots(double viewStart, double framesPerPx, double width, double slotPx, qint64 first, qint64 last)
{
    QVector<FilmSlot> cells;
    if (framesPerPx <= 0 || width <= 0 || slotPx <= 0 || last < first)
        return cells;
    // Slots anchored at absolute frames (a pan keeps every slot's frame); the frame snapped to a 1-2-5 grid not wider
    // than a slot (a zoom keeps most of them, so the cache answers)
    const double span = slotPx * framesPerPx;
    qint64 grid = 1;
    for (qint64 decade = 1; decade <= span; decade *= 10)
        for (const qint64 m : {1, 2, 5})
            if (decade * m <= span)
                grid = decade * m;
    const auto k0 = static_cast<qint64>(std::floor(viewStart / span));
    const auto k1 = static_cast<qint64>(std::ceil((viewStart + width * framesPerPx) / span));
    for (qint64 k = k0; k <= k1; ++k)
    {
        const qint64 frame = std::llround(static_cast<double>(k) * span / static_cast<double>(grid)) * grid;
        if (frame < first || frame > last)
            continue;
        const double x0 = (static_cast<double>(k) * span - viewStart) / framesPerPx;
        cells.append({frame, x0, x0 + slotPx, k});
    }
    return cells;
}

QVector<qint64> FilmOrder(const QVector<FilmSlot>& cells, double focusX)
{
    // Coarse first (every 4th slot, then every 2nd, then the rest: the whole strip reads early), nearest the focus first
    QVector<QPair<double, qint64>> ranked;
    ranked.reserve(cells.size());
    for (const FilmSlot& slot : cells)
    {
        const int level = slot.index % 4 == 0 ? 0 : (slot.index % 2 == 0 ? 1 : 2);
        const double distance = std::abs((slot.x0 + slot.x1) / 2 - focusX);
        ranked.append({level * 1e9 + distance, slot.frame});
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    QVector<qint64> order;
    order.reserve(ranked.size());
    for (const auto& r : ranked)
        order.append(r.second);
    return order;
}

}  // namespace studio
