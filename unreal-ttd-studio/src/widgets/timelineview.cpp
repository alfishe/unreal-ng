#include "widgets/timelineview.h"

#include "model/session.h"
#include "widgets/theme.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace studio
{
namespace
{
constexpr double kLanesTop = TimelineView::kRuler + 8;
constexpr double kMinFramesPerPx = 1.0 / 48.0;  // zoom in: down to one frame, 48 px wide
constexpr double kMinFill = 0.8;                 // zoom out: the history fills at least 80 % of the lanes
constexpr double kOverscroll = 0.1;              // pan: at most 10 % of the view past either end
constexpr double kMajorMinPx = 92;              // labelled ticks at least this far apart

/// A ruler step: labelled ticks every `major` units, `minor` ticks between; frames mode counts frames, else seconds
struct Ruler
{
    bool frames = true;
    qint64 major = 1;
    int minor = 1;
};

/// Ticks in frames while a labelled tick fits every few frames, else whole seconds (placed at the frame each second
/// starts in, so a machine at 48.83 fps still gets round labels). Frame labels only: frames at every zoom
Ruler PickRuler(double framesPerPx, double fps, bool framesOnly)
{
    if (framesOnly)
    {
        for (qint64 decade = 1; decade <= 100000000; decade *= 10)
            for (qint64 mantissa : {1, 2, 5})
            {
                const qint64 step = mantissa * decade;
                if (static_cast<double>(step) / framesPerPx >= kMajorMinPx)
                    return {true, step, mantissa == 2 ? 2 : 5};
            }
        return {true, 1000000000, 5};
    }
    for (qint64 step : {1, 2, 5, 10, 25})
        if (static_cast<double>(step) / framesPerPx >= kMajorMinPx && static_cast<double>(step) < fps)
            return {true, step, step % 5 == 0 ? 5 : (step == 2 ? 2 : 1)};
    const double pxPerSecond = fps / framesPerPx;
    for (qint64 step : {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600})
        if (static_cast<double>(step) * pxPerSecond >= kMajorMinPx)
            return {false, step, step == 15 || step == 900 ? 3 : (step % 5 == 0 ? 5 : 2)};
    return {false, 7200, 4};
}

QString Clock(qint64 seconds)
{
    return QStringLiteral("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'));
}
}  // namespace

TimelineView::TimelineView(Session& session, QWidget* parent) : QWidget(parent), _session(session)
{
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    const QSettings settings;
    _rulerTimecode = settings.value(QStringLiteral("timeline/rulerTimecode"), true).toBool();
    _rulerFrames = settings.value(QStringLiteral("timeline/rulerFrames"), true).toBool();
    if (!_rulerTimecode && !_rulerFrames)
        _rulerTimecode = _rulerFrames = true;
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & Session::kAttachedChange)
        {
            _autoFit = true;
            updateGeometry();
            update();
        }
        if (changes & Session::kBranchesChange)
            OnBranches();
        if (changes & (Session::kPositionChange | Session::kAttachedChange))
            OnPosition();
        // Play starts or stops (the shuttle, the machine, a recording): the active branch comes into view; between
        // them the lanes scroll freely
        if (changes & (Session::kSpeedChange | Session::kRunStateChange))
            RevealActiveLane();
    });
}

QSize TimelineView::sizeHint() const
{
    const int lanes = std::max(1, static_cast<int>(_session.Lanes().size()));
    // Room for up to 8 lanes; more scroll
    return {1200, static_cast<int>(kLanesTop) + std::min(lanes, 8) * kLaneHeight + 60};
}

QSize TimelineView::minimumSizeHint() const
{
    return {static_cast<int>(_header) + 200, static_cast<int>(kLanesTop) + kLaneHeight * 2 + 20};
}

void TimelineView::SetFollow(bool follow)
{
    _follow = follow;
    if (_follow)
        OnPosition();
}

double TimelineView::TimelineWidth() const
{
    return std::max(1.0, width() - _header);
}

double TimelineView::XOf(double frame) const
{
    return _header + (frame - _viewStart) / _framesPerPx;
}

double TimelineView::FrameAt(double x) const
{
    return _viewStart + (x - _header) * _framesPerPx;
}

double TimelineView::LaneY(int lane) const
{
    return kLanesTop + lane * kLaneHeight - _scrollY;
}

int TimelineView::LaneAt(double y) const
{
    if (y < kLanesTop)
        return -1;
    const int lane = static_cast<int>((y - kLanesTop + _scrollY) / kLaneHeight);
    return lane < _session.Lanes().size() ? lane : -1;
}

double TimelineView::MaxScrollY() const
{
    const double content = static_cast<double>(_session.Lanes().size()) * kLaneHeight + 8;
    return std::max(0.0, content - (height() - kLanesTop));
}

void TimelineView::ScrollTo(double y)
{
    const double clamped = std::clamp(y, 0.0, MaxScrollY());
    if (clamped == _scrollY)
        return;
    _scrollY = clamped;
    update();
}

void TimelineView::RevealActiveLane()
{
    const QVector<Lane>& lanes = _session.Lanes();
    const QVector<Branch>& rows = _session.Branches();
    for (int i = 0; i < lanes.size(); ++i)
        if (rows[lanes[i].branch].active)
        {
            const double top = i * kLaneHeight;
            const double view = height() - kLanesTop - 8;
            if (top < _scrollY)
                ScrollTo(top);
            else if (top + kLaneHeight > _scrollY + view)
                ScrollTo(top + kLaneHeight - view);
            return;
        }
}

QRectF TimelineView::ScrollTrack() const
{
    return QRectF(width() - 9, kLanesTop, 6, height() - kLanesTop - 4);
}

QRectF TimelineView::ScrollThumb() const
{
    const QRectF track = ScrollTrack();
    const double content = static_cast<double>(_session.Lanes().size()) * kLaneHeight + 8;
    const double h = std::max(24.0, track.height() * track.height() / std::max(content, track.height()));
    const double max = MaxScrollY();
    const double y = track.top() + (max > 0 ? (track.height() - h) * _scrollY / max : 0);
    return QRectF(track.left(), y, track.width(), h);
}

void TimelineView::FitAll()
{
    _autoFit = true;
    Refit();
}

QPair<double, double> TimelineView::HistorySpan() const
{
    const Position& pos = _session.GetPosition();
    qint64 end = pos.end;
    for (const Lane& lane : _session.Lanes())
        end = std::max(end, lane.end);
    return {static_cast<double>(pos.first), static_cast<double>(std::max(end, pos.first + 1))};
}

double TimelineView::MaxFramesPerPx() const
{
    const auto [first, end] = HistorySpan();
    return std::max(kMinFramesPerPx, (end - first) / (kMinFill * TimelineWidth()));
}

void TimelineView::Refit()
{
    const Position& pos = _session.GetPosition();
    if (!pos.valid)
        return;
    qint64 end = pos.end;
    for (const Lane& lane : _session.Lanes())
        end = std::max(end, lane.end);
    const double span = std::max<double>(static_cast<double>(end - pos.first), 50.0);
    _framesPerPx = span * 1.04 / TimelineWidth();
    _viewStart = static_cast<double>(pos.first) - span * 0.02;
    ClampView();
    update();
    emit viewChanged();
}

void TimelineView::ZoomBy(double factor)
{
    const Position& pos = _session.GetPosition();
    double x = XOf(static_cast<double>(pos.frame));
    if (x < _header || x > width())
        x = _header + TimelineWidth() / 2;
    ZoomAround(x, factor);
}

void TimelineView::ZoomAround(double x, double factor)
{
    _autoFit = false;
    const double anchor = FrameAt(x);
    _framesPerPx = std::clamp(_framesPerPx / factor, kMinFramesPerPx, MaxFramesPerPx());
    _viewStart = anchor - (x - _header) * _framesPerPx;
    ClampView();
    update();
    emit viewChanged();
}

void TimelineView::PanBy(double pixels)
{
    _autoFit = false;
    _viewStart += pixels * _framesPerPx;
    ClampView();
    update();
    emit viewChanged();
}

void TimelineView::ClampView()
{
    const Position& pos = _session.GetPosition();
    if (!pos.valid)
        return;
    // The zoom within its range (the history grows, the window resizes), then the view at most kOverscroll past the
    // ends; a history narrower than that stays centered
    _framesPerPx = std::clamp(_framesPerPx, kMinFramesPerPx, MaxFramesPerPx());
    const auto [first, end] = HistorySpan();
    const double visible = TimelineWidth() * _framesPerPx;
    const double lo = first - visible * kOverscroll;
    const double hi = end + visible * kOverscroll - visible;
    _viewStart = hi < lo ? (lo + hi) / 2 : std::clamp(_viewStart, lo, hi);
}

void TimelineView::OnPosition()
{
    const Position& pos = _session.GetPosition();
    UpdateHeader();  // the lengths in the tree grow with a recording
    if (_autoFit)
        Refit();
    else if (_follow && pos.valid && _drag != Drag::Scrub)
    {
        const double x = XOf(static_cast<double>(pos.frame));
        const double w = TimelineWidth();
        if (x < _header || x > _header + w * 0.97)
        {
            // Page: the playhead back at 15 % of the view
            _viewStart = static_cast<double>(pos.frame) - w * 0.15 * _framesPerPx;
            ClampView();
            emit viewChanged();
        }
    }
    update();
}

double TimelineView::HeaderWidth() const
{
    // One branch: no tree to show, the lane takes the whole width. Else as wide as the widest row (indent, chevron,
    // icon, name, pin, length), within bounds
    const QVector<Lane>& lanes = _session.Lanes();
    const QVector<Branch>& rows = _session.Branches();
    if (lanes.size() < 2)
        return 0;
    const QFontMetricsF nameMetrics(theme::Ui(12.5, QFont::DemiBold));
    const QFontMetricsF lengthMetrics(theme::Mono(10.5));
    double widest = 0;
    for (const Lane& lane : lanes)
    {
        const Branch& b = rows[lane.branch];
        const QString name = b.name.isEmpty() ? QStringLiteral("trunk") : b.name;
        const double w = 14 + lane.depth * 18 + 12 + 21 + nameMetrics.horizontalAdvance(name) + (b.pinned ? 16 : 0) +
                         8 + lengthMetrics.horizontalAdvance(QStringLiteral("%1 fr").arg(theme::Grouped(b.length))) +
                         12;
        widest = std::max(widest, w);
    }
    return std::clamp(std::ceil(widest), 150.0, static_cast<double>(kHeader));
}

void TimelineView::UpdateHeader()
{
    const double header = HeaderWidth();
    if (header == _header)
        return;
    // Keep the frame under the left edge of the lanes; a fitted view refits to the new width
    _header = header;
    if (_autoFit)
        Refit();
    else
        ClampView();
}

void TimelineView::OnBranches()
{
    UpdateHeader();
    ScrollTo(_scrollY);  // fewer lanes: back within range
    // A switch or a fork makes another branch active: it comes into view (a branch list refresh alone does not scroll)
    int active = -1;
    for (const Branch& b : _session.Branches())
        if (b.active)
            active = b.id;
    if (active != _revealedBranch)
    {
        _revealedBranch = active;
        RevealActiveLane();
    }
    if (_autoFit)
        Refit();
    updateGeometry();
    update();
}

void TimelineView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    ScrollTo(_scrollY);
    if (_autoFit)
        Refit();
    else
        ClampView();
}

/// region <Painting>

void TimelineView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kBg);
    p.fillRect(QRectF(_header, 0, width() - _header, kRuler), theme::kPanel2);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, kRuler - 0.5), QPointF(width(), kRuler - 0.5));
    if (_header > 0)
    {
        p.fillRect(QRectF(0, 0, _header, height()), theme::kPanel);
        p.drawLine(QPointF(_header - 0.5, 0), QPointF(_header - 0.5, height()));
        QFont title = theme::Ui(10, QFont::DemiBold);
        title.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
        p.setFont(title);
        p.setPen(theme::kDim);
        const auto [above, below] = HiddenLanes();
        const int total = static_cast<int>(_session.Lanes().size());
        // More lanes than fit: the title says which part is in view
        const QString count = above + below == 0
                                  ? QString::number(total)
                                  : QStringLiteral("%1–%2 of %3").arg(above + 1).arg(total - below).arg(total);
        p.drawText(QRectF(14, 0, _header - 28, kRuler), Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("BRANCHES  %1").arg(count));
    }

    const Position& pos = _session.GetPosition();
    if (!_session.Attached())
    {
        PaintEmpty(p, QStringLiteral("Waiting for an emulator…"));
        return;
    }
    if (!pos.valid)
    {
        PaintEmpty(p, QStringLiteral("Reading the history…"));
        return;
    }
    p.save();
    p.setClipRect(QRectF(_header, 0, width() - _header, height()));
    // Outside the history: sunk
    const double x0 = XOf(static_cast<double>(pos.first));
    if (x0 > _header)
        p.fillRect(QRectF(_header, kRuler, x0 - _header, height() - kRuler), theme::kSunk);
    PaintRuler(p);
    PaintLanes(p);
    if (!pos.history)
        PaintEmpty(p, QStringLiteral("No history yet: record (R) to start one"));
    PaintPlayhead(p);
    p.restore();
    if (_header > 0)
        PaintHeader(p);
    PaintScrollBar(p);
}

void TimelineView::PaintEmpty(QPainter& p, const QString& text)
{
    p.setFont(theme::Ui(13, QFont::Medium));
    p.setPen(theme::kDim);
    p.drawText(QRectF(_header, kRuler, width() - _header, height() - kRuler), Qt::AlignCenter, text);
}

QRectF TimelineView::FlagRect(QPainter& p) const
{
    const Position& pos = _session.GetPosition();
    const double x = std::round(XOf(static_cast<double>(pos.frame))) + 0.5;
    p.setFont(theme::Mono(11, QFont::Bold));
    const double w = p.fontMetrics().horizontalAdvance(QStringLiteral("F %1").arg(pos.frame)) + 14;
    QRectF flag(x - w / 2, 4, w, 17);
    flag.moveLeft(std::clamp(flag.left(), static_cast<double>(_header) + 1, width() - w - 1));
    return flag;
}

void TimelineView::PaintRuler(QPainter& p)
{
    const Position& pos = _session.GetPosition();
    const Ruler ruler = PickRuler(_framesPerPx, pos.fps, !_rulerTimecode);
    const QRectF flag = FlagRect(p).adjusted(-6, 0, 6, 0);
    const QFont labelFont = theme::Mono(10.5, QFont::Medium);
    const QFont smallFont = theme::Mono(9.5);
    p.setFont(labelFont);
    const QFontMetricsF metrics(labelFont);
    const QFontMetricsF small(smallFont);
    // Ticks in the ruler's unit: frames, or seconds placed at the frame each second starts in
    const double unitFrames = ruler.frames ? 1.0 : pos.fps;
    const double minorUnits = static_cast<double>(ruler.major) / ruler.minor;
    const double left = FrameAt(_header) / unitFrames;
    const double right = FrameAt(width()) / unitFrames;
    for (qint64 k = static_cast<qint64>(std::floor(left / minorUnits)); k * minorUnits <= right; ++k)
    {
        const double units = k * minorUnits;
        const double frame = ruler.frames ? units : std::ceil(units * pos.fps - 1e-9);
        const double x = std::round(XOf(frame)) + 0.5;
        const bool major = k % ruler.minor == 0;
        p.setPen(QPen(major ? theme::kLine2 : theme::kLine, 1));
        p.drawLine(QPointF(x, kRuler - (major ? 10 : 5)), QPointF(x, kRuler - 1));
        if (!major)
            continue;
        // A faint guide through the lanes at each labelled tick
        p.setPen(QPen(theme::kGrid, 1));
        p.drawLine(QPointF(x, kRuler), QPointF(x, height()));
        const qint64 value = std::llround(units);
        // Timecode: m:ss:ff on frame ticks, m:ss on second ticks; frames: the tick's frame number; both: the timecode
        // with the frame number under it
        const qint64 tickFrame = std::llround(frame);
        const QString timecode = ruler.frames ? theme::Time(tickFrame, pos.fps) : Clock(value);
        const QString frameText = theme::Grouped(tickFrame);
        const bool both = _rulerTimecode && _rulerFrames;
        const QString label = _rulerTimecode ? timecode : frameText;
        const QRectF box(x + 5, 2, std::max(metrics.horizontalAdvance(label), both ? small.horizontalAdvance(frameText) : 0.0),
                         both ? 26 : 16);
        if (box.intersects(flag))
            continue;  // under the playhead's flag
        const bool strong = (value / ruler.major) % 5 == 0;
        p.setPen(strong ? theme::kText : theme::kDim);
        p.drawText(QPointF(x + 5, both ? 12 : 15), label);
        if (both)
        {
            p.setFont(smallFont);
            p.setPen(theme::kDim2);
            p.drawText(QPointF(x + 5, 24), frameText);
            p.setFont(labelFont);
        }
    }
}

void TimelineView::PaintLanes(QPainter& p)
{
    const QVector<Lane>& lanes = _session.Lanes();
    const QVector<Branch>& rows = _session.Branches();
    p.save();
    p.setClipRect(QRectF(_header, kRuler, width() - _header, height() - kRuler), Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);
    // Only the lanes in view (a fork's link from a parent above the view is clipped)
    const int firstLane = std::max(0, static_cast<int>(_scrollY / kLaneHeight) - 1);
    const int lastLane = std::min(static_cast<int>(lanes.size()) - 1,
                                  static_cast<int>((_scrollY + height() - kLanesTop) / kLaneHeight) + 1);
    for (int i = firstLane; i <= lastLane; ++i)
    {
        const Lane& lane = lanes[i];
        const Branch& b = rows[lane.branch];
        const double y = LaneY(i);
        const double cy = y + kLaneHeight / 2.0;
        if (b.active)
            p.fillRect(QRectF(_header, y, width() - _header, kLaneHeight), theme::Alpha(theme::kAccent, theme::IsDark() ? 14 : 22));
        else if (i == _hoverLane)
            p.fillRect(QRectF(_header, y, width() - _header, kLaneHeight), theme::kSelection);
        const QColor color = b.active ? theme::kAccent : (b.onLineage ? theme::kLaneLineage : theme::kLane);
        const double xs = XOf(static_cast<double>(lane.start));
        const double xe = std::max(xs + 2, XOf(static_cast<double>(lane.end)));
        // Fork: from the parent's lane down to this one
        if (lane.parentLane >= 0)
        {
            const double py = LaneY(lane.parentLane) + kLaneHeight / 2.0;
            QColor link = color;
            link.setAlpha(170);
            p.setPen(QPen(link, 1.25));
            p.drawLine(QPointF(xs, py + 3), QPointF(xs, cy));
            p.setPen(Qt::NoPen);
            p.setBrush(link);
            p.drawEllipse(QPointF(xs, py), 3.0, 3.0);
        }
        const double h = b.active ? 8.0 : 6.0;
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(xs, cy - h / 2, xe - xs, h), h / 2, h / 2);
    }
    p.setRenderHint(QPainter::Antialiasing, false);
    p.restore();
}

QPair<int, int> TimelineView::HiddenLanes() const
{
    // Lanes at least half out of view count as hidden
    const int total = static_cast<int>(_session.Lanes().size());
    const double view = height() - kLanesTop;
    const int above = std::clamp(static_cast<int>(std::floor(_scrollY / kLaneHeight + 0.5)), 0, total);
    const int shown = static_cast<int>(std::floor((_scrollY + view) / kLaneHeight + 0.5));
    return {above, std::clamp(total - shown, 0, total - above)};
}

void TimelineView::PaintScrollBar(QPainter& p)
{
    if (MaxScrollY() <= 0)
        return;
    // A fade and a "N more" tag at each edge that hides lanes
    const auto [above, below] = HiddenLanes();
    const QFont tagFont = theme::Ui(10.5, QFont::DemiBold);
    const QFontMetricsF tagMetrics(tagFont);
    auto edge = [&](bool top, int hidden) {
        if (hidden <= 0)
            return;
        const double y0 = top ? kLanesTop - 8 : height() - 22.0;
        QLinearGradient fade(0, y0, 0, y0 + 22);
        fade.setColorAt(top ? 0.0 : 1.0, theme::kBg);
        fade.setColorAt(top ? 1.0 : 0.0, theme::Alpha(theme::kBg, 0));
        p.fillRect(QRectF(0, y0, width(), 22), fade);
        const QString text = QStringLiteral("%1 %2 more").arg(top ? QStringLiteral("▲") : QStringLiteral("▼")).arg(hidden);
        const double w = tagMetrics.horizontalAdvance(text) + 16;
        const QRectF tag(width() - 18 - w, top ? kLanesTop - 4 : height() - 22.0, w, 18);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(theme::kLine2, 1));
        p.setBrush(theme::kPanel2);
        p.drawRoundedRect(tag, 9, 9);
        p.setFont(tagFont);
        p.setPen(theme::kText);
        p.drawText(tag, Qt::AlignCenter, text);
        p.setRenderHint(QPainter::Antialiasing, false);
    };
    edge(true, above);
    edge(false, below);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(theme::Alpha(theme::kLine2, 90));
    p.drawRoundedRect(ScrollTrack(), 3, 3);
    p.setBrush(_drag == Drag::Scroll ? theme::kDim : theme::kLine2);
    p.drawRoundedRect(ScrollThumb(), 3, 3);
    p.setRenderHint(QPainter::Antialiasing, false);
}

void TimelineView::PaintHeader(QPainter& p)
{
    const QVector<Lane>& lanes = _session.Lanes();
    const QVector<Branch>& rows = _session.Branches();
    p.save();
    p.setClipRect(QRectF(0, kRuler, _header - 1, height() - kRuler));
    const int firstRow = std::max(0, static_cast<int>(_scrollY / kLaneHeight) - 1);
    const int lastRow = std::min(static_cast<int>(lanes.size()) - 1,
                                 static_cast<int>((_scrollY + height() - kLanesTop) / kLaneHeight) + 1);
    for (int i = firstRow; i <= lastRow; ++i)
    {
        const Lane& lane = lanes[i];
        const Branch& b = rows[lane.branch];
        const double y = LaneY(i);
        const QRectF row(0, y, _header - 1, kLaneHeight);
        if (b.active)
            p.fillRect(row, theme::Alpha(theme::kAccent, theme::IsDark() ? 18 : 30));
        else if (i == _hoverLane)
            p.fillRect(row, theme::kSelection);
        const double indent = 14 + lane.depth * 18;
        // Tree guide: an elbow from the parent
        if (lane.depth > 0)
        {
            p.setPen(QPen(theme::kLine2, 1));
            const double gx = indent - 11;
            p.drawLine(QPointF(gx, y - kLaneHeight / 2.0 + 6), QPointF(gx, y + kLaneHeight / 2.0));
            p.drawLine(QPointF(gx, y + kLaneHeight / 2.0), QPointF(gx + 6, y + kLaneHeight / 2.0));
        }
        const QColor text = b.active ? theme::kAccent : theme::kText;
        double x = indent;
        if (b.children > 0)
            theme::DrawIcon(p, QStringLiteral("chevron-down"), QRectF(x - 2, y, 12, kLaneHeight), 12, theme::kDim2);
        x += 12;
        theme::DrawIcon(p, QStringLiteral("branch"), QRectF(x, y, 16, kLaneHeight), 14,
                        b.active ? theme::kAccent : theme::kDim);
        x += 21;
        const QString length = QStringLiteral("%1 fr").arg(theme::Grouped(b.length));
        p.setFont(theme::Mono(10.5));
        const double lengthWidth = p.fontMetrics().horizontalAdvance(length);
        p.setPen(theme::kDim2);
        p.drawText(QRectF(0, y, _header - 12, kLaneHeight), Qt::AlignVCenter | Qt::AlignRight, length);
        p.setFont(theme::Ui(12.5, b.active ? QFont::DemiBold : QFont::Medium));
        p.setPen(text);
        const double room = _header - 12 - lengthWidth - 8 - x - (b.pinned ? 16 : 0);
        const QString name = p.fontMetrics().elidedText(b.name.isEmpty() ? QStringLiteral("trunk") : b.name,
                                                        Qt::ElideRight, static_cast<int>(std::max(10.0, room)));
        p.drawText(QRectF(x, y, room, kLaneHeight), Qt::AlignVCenter | Qt::AlignLeft, name);
        if (b.pinned)
        {
            const double nx = x + p.fontMetrics().horizontalAdvance(name) + 5;
            theme::DrawIcon(p, QStringLiteral("star"), QRectF(nx, y, 12, kLaneHeight), 11, theme::kAccent);
        }
    }
    p.restore();
}

void TimelineView::PaintPlayhead(QPainter& p)
{
    const Position& pos = _session.GetPosition();
    const qint64 target = _session.TargetFrame();
    if (target != pos.frame)
    {
        const double tx = std::round(XOf(static_cast<double>(target))) + 0.5;
        QPen ghost(theme::Alpha(theme::kAccent, 120), 1, Qt::DashLine);
        p.setPen(ghost);
        p.drawLine(QPointF(tx, kRuler), QPointF(tx, height()));
    }
    const double x = std::round(XOf(static_cast<double>(pos.frame))) + 0.5;
    p.setPen(QPen(theme::kAccent, 1.5));
    p.drawLine(QPointF(x, kRuler - 4), QPointF(x, height()));
    // The frame flag on the ruler
    p.setRenderHint(QPainter::Antialiasing, true);
    const QString label = QStringLiteral("F %1").arg(pos.frame);
    const QRectF flag = FlagRect(p);
    p.setPen(Qt::NoPen);
    p.setBrush(theme::kAccent);
    p.drawRoundedRect(flag, 4, 4);
    QPainterPath notch;
    notch.moveTo(x - 4, flag.bottom());
    notch.lineTo(x + 4, flag.bottom());
    notch.lineTo(x, flag.bottom() + 5);
    notch.closeSubpath();
    p.drawPath(notch);
    p.setPen(theme::kOnAccent);
    p.drawText(flag, Qt::AlignCenter, label);
    p.setRenderHint(QPainter::Antialiasing, false);
}

/// endregion </Painting>

/// region <Input>

void TimelineView::wheelEvent(QWheelEvent* event)
{
    if (!_session.GetPosition().valid)
        return;
    const QPoint angle = event->angleDelta();
    const QPoint pixels = event->pixelDelta();
    const double x = std::max<double>(_header, event->position().x());
    // Over the branch tree (or with Alt): the lanes scroll up and down
    if (MaxScrollY() > 0 && (event->position().x() < _header || (event->modifiers() & Qt::AltModifier)))
    {
        const double dy = pixels.isNull() ? angle.y() / 120.0 * kLaneHeight * 3 : pixels.y();
        ScrollTo(_scrollY - (dy != 0 ? dy : (pixels.isNull() ? angle.x() / 120.0 * kLaneHeight * 3 : pixels.x())));
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::ShiftModifier)
    {
        PanBy(-(angle.y() != 0 ? angle.y() : angle.x()) / 2.0);
    }
    else if (std::abs(angle.x()) > std::abs(angle.y()))
    {
        PanBy(-(pixels.isNull() ? angle.x() / 2.0 : pixels.x()));
    }
    else if (angle.y() != 0)
    {
        ZoomAround(x, std::pow(1.15, angle.y() / 120.0));
    }
    event->accept();
}

bool TimelineView::event(QEvent* event)
{
    if (event->type() == QEvent::NativeGesture)
    {
        auto* gesture = static_cast<QNativeGestureEvent*>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture)
        {
            ZoomAround(std::max<double>(_header, gesture->position().x()), 1.0 + gesture->value());
            return true;
        }
    }
    if (event->type() == QEvent::ToolTip)
    {
        auto* help = static_cast<QHelpEvent*>(event);
        const int lane = LaneAt(help->pos().y());
        if (lane >= 0)
        {
            const Lane& l = _session.Lanes()[lane];
            const Branch& b = _session.Branches()[l.branch];
            const double fps = _session.GetPosition().fps;
            QString text = QStringLiteral("<b>%1</b><br>").arg((b.name.isEmpty() ? QStringLiteral("trunk") : b.name).toHtmlEscaped());
            if (b.forkFrame >= 0)
                text += QStringLiteral("forked at F %1 (%2)<br>").arg(b.forkFrame).arg(theme::Time(b.forkFrame, fps));
            text += QStringLiteral("%1 frames · ends F %2").arg(b.length).arg(b.endFrame);
            if (!b.createdBy.isEmpty())
                text += QStringLiteral("<br>by %1").arg(b.createdBy.toHtmlEscaped());
            if (!b.note.isEmpty())
                text += QStringLiteral("<br><i>%1</i>").arg(b.note.toHtmlEscaped());
            QToolTip::showText(help->globalPos(), text, this);
        }
        else
            QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

void TimelineView::mousePressEvent(QMouseEvent* event)
{
    const QPointF at = event->position();
    if (!_session.GetPosition().valid)
        return;
    if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton)
    {
        _drag = Drag::Pan;
        _dragX = at.x();
        _pressAt = at;
        _panMoved = false;
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;
    if (MaxScrollY() > 0 && ScrollTrack().adjusted(-4, 0, 4, 0).contains(at))
    {
        // The thumb drags; a press on the track jumps the thumb's center there
        const QRectF thumb = ScrollThumb();
        if (!thumb.contains(at))
            ScrollTo(MaxScrollY() * (at.y() - ScrollTrack().top() - thumb.height() / 2) /
                     std::max(1.0, ScrollTrack().height() - thumb.height()));
        _drag = Drag::Scroll;
        _dragX = at.y() - ScrollThumb().top();
        return;
    }
    const int lane = LaneAt(at.y());
    if (at.x() < _header)
    {
        // The tree: switch to that branch where it arrives
        if (lane >= 0)
        {
            const Branch& b = _session.Branches()[_session.Lanes()[lane].branch];
            if (!b.active)
                _session.SwitchBranch(b.id);
        }
        return;
    }
    const qint64 frame = std::llround(FrameAt(at.x()));
    if (lane >= 0)
    {
        const Lane& l = _session.Lanes()[lane];
        const Branch& b = _session.Branches()[l.branch];
        if (!b.active && frame >= l.start && frame <= l.end)
        {
            _session.SwitchBranch(b.id, frame);
            return;
        }
    }
    _drag = Drag::Scrub;
    _session.SetSpeed(0);
    _session.Seek(frame);
}

void TimelineView::mouseMoveEvent(QMouseEvent* event)
{
    const QPointF at = event->position();
    if (_drag == Drag::Pan)
    {
        if ((at - _pressAt).manhattanLength() > 3)
            _panMoved = true;
        PanBy(_dragX - at.x());
        _dragX = at.x();
        return;
    }
    if (_drag == Drag::Scroll)
    {
        const QRectF track = ScrollTrack();
        const double room = std::max(1.0, track.height() - ScrollThumb().height());
        ScrollTo(MaxScrollY() * (at.y() - _dragX - track.top()) / room);
        return;
    }
    if (_drag == Drag::Scrub)
    {
        _session.Seek(std::llround(FrameAt(std::max<double>(_header, at.x()))));
        return;
    }
    const int lane = LaneAt(at.y());
    if (lane != _hoverLane)
    {
        _hoverLane = lane;
        update();
    }
}

void TimelineView::mouseReleaseEvent(QMouseEvent* event)
{
    const bool click = _drag == Drag::Pan && !_panMoved && event->button() == Qt::RightButton;
    if (_drag == Drag::Pan)
        unsetCursor();
    if (_drag == Drag::Scroll)
        update();
    _drag = Drag::None;
    // A right click without a drag on the ruler: what its labels show
    if (click && _pressAt.y() < kRuler && _pressAt.x() >= _header)
        RulerMenu(event->globalPosition().toPoint());
}

void TimelineView::RulerMenu(const QPoint& at)
{
    QMenu menu(this);
    QAction* timecode = menu.addAction(QStringLiteral("Timecode"));
    QAction* frames = menu.addAction(QStringLiteral("Frames"));
    timecode->setCheckable(true);
    frames->setCheckable(true);
    timecode->setChecked(_rulerTimecode);
    frames->setChecked(_rulerFrames);
    // The only one on cannot go off: the ruler always labels its ticks
    timecode->setEnabled(_rulerFrames);
    frames->setEnabled(_rulerTimecode);
    connect(timecode, &QAction::toggled, this, [this](bool on) { SetRulerLabels(on, _rulerFrames); });
    connect(frames, &QAction::toggled, this, [this](bool on) { SetRulerLabels(_rulerTimecode, on); });
    menu.exec(at);
}

void TimelineView::SetRulerLabels(bool timecode, bool frames)
{
    if (!timecode && !frames)
        return;
    _rulerTimecode = timecode;
    _rulerFrames = frames;
    QSettings settings;
    settings.setValue(QStringLiteral("timeline/rulerTimecode"), timecode);
    settings.setValue(QStringLiteral("timeline/rulerFrames"), frames);
    update();
}

void TimelineView::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && event->position().y() < kRuler)
        FitAll();
}

void TimelineView::leaveEvent(QEvent*)
{
    if (_hoverLane != -1)
    {
        _hoverLane = -1;
        update();
    }
}

/// endregion </Input>

}  // namespace studio
