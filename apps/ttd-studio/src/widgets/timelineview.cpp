#include "widgets/timelineview.h"

#include "emulator/video/displaygeometry.h"
#include "model/session.h"
#include "model/thumbnails.h"
#include "widgets/palettepicker.h"
#include "widgets/tageditor.h"
#include "widgets/theme.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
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
constexpr double kColorBar = 4;                  // a branch's color, left of its icon in the tree
constexpr int kMarkTags = 8;                     // the core's limit on a mark's tags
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

TimelineView::TimelineView(Session& session, Thumbnails* thumbnails, QWidget* parent)
    : QWidget(parent), _session(session), _thumbnails(thumbnails)
{
    if (_thumbnails != nullptr)
        connect(_thumbnails, &Thumbnails::changed, this, qOverload<>(&QWidget::update));
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(QStringLiteral("Timeline"));
    // A deleted (or no longer listed) branch is no longer selected
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (!(changes & Session::kBranchesChange) || _selectedBranch < 0)
            return;
        const QVector<Branch>& rows = _session.Branches();
        if (std::none_of(rows.begin(), rows.end(), [this](const Branch& b) { return b.id == _selectedBranch; }))
            SelectBranch(-1);
    });
    // What the timeline holds, not where the playhead runs (the transport's readout says that): the branches and
    // the history's span
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (!(changes & (Session::kBranchesChange | Session::kAttachedChange | Session::kPositionChange)))
            return;
        const Position& pos = _session.GetPosition();
        QString text = QStringLiteral("no history");
        if (pos.valid && pos.history)
        {
            QString active = QStringLiteral("main");
            for (const Branch& b : _session.Branches())
                if (b.active)
                    active = DisplayName(b.name);
            text = QStringLiteral("%1 branches, on %2; history frames %3 to %4")
                       .arg(std::max<qsizetype>(1, _session.Branches().size()))
                       .arg(active)
                       .arg(pos.first)
                       .arg(pos.end);
        }
        if (accessibleDescription() != text)
            setAccessibleDescription(text);
    });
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
        if (changes & Session::kMarksChange)
            update();
        if (changes & (Session::kInputsChange | Session::kAttachedChange))
        {
            const int rowsBefore = static_cast<int>(_inputRows.size());
            _inputRows = InputRows(_session.InputSpans(), kInputRows);
            _inputHover = -1;
            if (_inputRows.size() != rowsBefore)
            {
                ScrollTo(_scrollY);  // the lanes lost or gained room
                updateGeometry();
            }
            update();
        }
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
    return {1200, static_cast<int>(kLanesTop) + std::min(lanes, 8) * kLaneHeight + 60 + (_thumbnails ? kFilmHeight : 0) +
                      static_cast<int>(InputHeight())};
}

QSize TimelineView::minimumSizeHint() const
{
    return {static_cast<int>(_header) + 200,
            static_cast<int>(kLanesTop) + kLaneHeight * 2 + 20 + (_thumbnails ? kFilmHeight : 0) +
                static_cast<int>(InputHeight())};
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

double TimelineView::LanesBottom() const
{
    return InputTop();
}

double TimelineView::InputHeight() const
{
    return _inputRows.isEmpty() ? 0 : kInputTitle + static_cast<double>(_inputRows.size()) * kInputRow + 4;
}

double TimelineView::InputTop() const
{
    return FilmTop() - InputHeight();
}

double TimelineView::FilmTop() const
{
    return height() - (_thumbnails != nullptr ? kFilmHeight : 0);
}

int TimelineView::LaneAt(double y) const
{
    if (y < kLanesTop || y >= LanesBottom())
        return -1;
    const int lane = static_cast<int>((y - kLanesTop + _scrollY) / kLaneHeight);
    return lane < _session.Lanes().size() ? lane : -1;
}

double TimelineView::MaxScrollY() const
{
    const double content = static_cast<double>(_session.Lanes().size()) * kLaneHeight + 8;
    return std::max(0.0, content - (LanesBottom() - kLanesTop));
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
            const double view = LanesBottom() - kLanesTop - 8;
            if (top < _scrollY)
                ScrollTo(top);
            else if (top + kLaneHeight > _scrollY + view)
                ScrollTo(top + kLaneHeight - view);
            return;
        }
}

QRectF TimelineView::ScrollTrack() const
{
    return QRectF(width() - 9, kLanesTop, 6, LanesBottom() - kLanesTop - 4);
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
    // As wide as the widest row (indent, chevron, icon, name, pin, length), within bounds. One branch shows too: its
    // name is where its menu and the selection for Delete are (owner, 2026-12-04)
    const QVector<Lane>& lanes = _session.Lanes();
    const QVector<Branch>& rows = _session.Branches();
    if (lanes.isEmpty())
        return 0;
    const QFontMetricsF nameMetrics(theme::Ui(12.5, QFont::DemiBold));
    const QFontMetricsF lengthMetrics(theme::Mono(10.5));
    if (lanes.size() == 1)
    {
        // One branch: no tree, just its name (icon, name, pin), as narrow as that
        const Branch& b = rows[lanes.first().branch];
        const QString name = DisplayName(b.name);
        return std::ceil(10 + kColorBar + 3 + 21 + nameMetrics.horizontalAdvance(name) + (b.pinned ? 16 : 0) + 12);
    }
    double widest = 0;
    for (const Lane& lane : lanes)
    {
        const Branch& b = rows[lane.branch];
        const QString name = DisplayName(b.name);
        const double w = 14 + lane.depth * 18 + 12 + kColorBar + 3 + 21 + nameMetrics.horizontalAdvance(name) + (b.pinned ? 16 : 0) +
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
        if (total > 1)  // one branch: a narrow column with its name only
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
    PaintMarks(p);
    PaintInputs(p);
    PaintFilmstrip(p);
    if (!pos.history)
        PaintEmpty(p, QStringLiteral("No history yet: record (R) to start one"));
    PaintPlayhead(p);
    p.restore();
    if (_header > 0)
        PaintHeader(p);
    PaintScrollBar(p);
    PaintHoverCard(p);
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
        p.drawLine(QPointF(x, kRuler), QPointF(x, LanesBottom()));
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
    p.setClipRect(QRectF(_header, kRuler, width() - _header, LanesBottom() - kRuler), Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);
    // Only the lanes in view (a fork's link from a parent above the view is clipped)
    const int firstLane = std::max(0, static_cast<int>(_scrollY / kLaneHeight) - 1);
    const int lastLane = std::min(static_cast<int>(lanes.size()) - 1,
                                  static_cast<int>((_scrollY + LanesBottom() - kLanesTop) / kLaneHeight) + 1);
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
        // The branch's own color (main one, the forks another, or the one set); the machine's branch at full
        // strength and thicker, its ancestors a little faded, the rest more
        QColor color = theme::BranchColor(b.color, b.parent < 0);
        if (!b.active)
            color.setAlphaF(b.onLineage ? 0.75 : 0.5);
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
    const double view = LanesBottom() - kLanesTop;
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
        const double y0 = top ? kLanesTop - 8 : LanesBottom() - 22.0;
        QLinearGradient fade(0, y0, 0, y0 + 22);
        fade.setColorAt(top ? 0.0 : 1.0, theme::kBg);
        fade.setColorAt(top ? 1.0 : 0.0, theme::Alpha(theme::kBg, 0));
        p.fillRect(QRectF(0, y0, width(), 22), fade);
        const QString text = QStringLiteral("%1 %2 more").arg(top ? QStringLiteral("▲") : QStringLiteral("▼")).arg(hidden);
        const double w = tagMetrics.horizontalAdvance(text) + 16;
        const QRectF tag(width() - 18 - w, top ? kLanesTop - 4 : LanesBottom() - 22.0, w, 18);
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
    p.setClipRect(QRectF(0, kRuler, _header - 1, LanesBottom() - kRuler));
    const int firstRow = std::max(0, static_cast<int>(_scrollY / kLaneHeight) - 1);
    const int lastRow = std::min(static_cast<int>(lanes.size()) - 1,
                                 static_cast<int>((_scrollY + LanesBottom() - kLanesTop) / kLaneHeight) + 1);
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
        if (b.id == _selectedBranch)
        {
            // The selection (what Delete acts on): a frame, apart from the active branch's fill
            p.setPen(QPen(theme::Alpha(theme::kAccent, 200), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(row.adjusted(2.5, 1.5, -2.5, -1.5), 4, 4);
        }
        const bool alone = _session.Lanes().size() == 1;  // the narrow column: icon and name only
        const double indent = alone ? -2 : 14 + lane.depth * 18;
        // Tree guide: an elbow from the parent
        if (lane.depth > 0)
        {
            p.setPen(QPen(theme::kLine2, 1));
            const double gx = indent - 11;
            p.drawLine(QPointF(gx, y - kLaneHeight / 2.0 + 6), QPointF(gx, y + kLaneHeight / 2.0));
            p.drawLine(QPointF(gx, y + kLaneHeight / 2.0), QPointF(gx + 6, y + kLaneHeight / 2.0));
        }
        double x = indent;
        if (b.children > 0)
            theme::DrawIcon(p, QStringLiteral("chevron-down"), QRectF(x - 2, y, 12, kLaneHeight), 12, theme::kDim2);
        x += 12;
        // The branch's color as a bar left of its icon; the name stays in the text ink (readable on every color)
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::BranchColor(b.color, b.parent < 0));
        p.drawRoundedRect(QRectF(x, y + 5, kColorBar, kLaneHeight - 10), 1.5, 1.5);
        p.setRenderHint(QPainter::Antialiasing, false);
        x += kColorBar + 3;
        theme::DrawIcon(p, QStringLiteral("branch"), QRectF(x, y, 16, kLaneHeight), 14,
                        b.active ? theme::kText : theme::kDim);
        x += 21;
        const QString length = alone ? QString() : QStringLiteral("%1 fr").arg(theme::Grouped(b.length));
        p.setFont(theme::Mono(10.5));
        const double lengthWidth = alone ? -8 : p.fontMetrics().horizontalAdvance(length);
        p.setPen(theme::kDim2);
        p.drawText(QRectF(0, y, _header - 12, kLaneHeight), Qt::AlignVCenter | Qt::AlignRight, length);
        p.setFont(theme::Ui(12.5, b.active ? QFont::DemiBold : QFont::Medium));
        p.setPen(theme::kText);
        const double room = _header - 12 - lengthWidth - 8 - x - (b.pinned ? 16 : 0);
        const QString name = p.fontMetrics().elidedText(DisplayName(b.name),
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

double TimelineView::SlotWidth() const
{
    // The shape the monitors draw a picture in (the CRT's frame), at the strip's height
    QSize size = _session.Picture().size();
    if (size.isEmpty())
        size = QSize(352, 288);
    const DisplayGeometry::Size shape =
        DisplayGeometry::DisplayFrame(static_cast<uint16_t>(size.width()), static_cast<uint16_t>(size.height()));
    const double w = shape.width > 0 ? shape.width : size.width();
    const double h = shape.height > 0 ? shape.height : size.height();
    return std::round(kThumbHeight * w / h) + 2;
}

void TimelineView::PaintFilmstrip(QPainter& p)
{
    if (_thumbnails == nullptr)
        return;
    const double top = FilmTop();
    p.save();
    p.setClipping(false);
    p.fillRect(QRectF(0, top, width(), kFilmHeight), theme::kPanel2);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, top + 0.5), QPointF(width(), top + 0.5));
    if (_header > 0)
    {
        QFont title = theme::Ui(10, QFont::DemiBold);
        title.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
        p.setFont(title);
        p.setPen(theme::kDim);
        p.drawText(QRectF(14, top, _header - 28, kFilmHeight), Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("FILMSTRIP"));
        const QString waiting = _thumbnails->Waiting();
        if (!waiting.isEmpty() && _session.GetPosition().history)
        {
            p.setFont(theme::Ui(10.5));
            p.setPen(theme::kDim2);
            p.drawText(QRectF(14, top, _header - 28, kFilmHeight - 8), Qt::AlignBottom | Qt::AlignLeft,
                       QStringLiteral("waits: %1").arg(waiting));
        }
    }
    p.setClipRect(QRectF(_header, top + 1, width() - _header, kFilmHeight - 1));
    qint64 first = 0;
    qint64 last = -1;
    if (!_session.PastFrames(first, last))
    {
        p.restore();
        return;
    }
    const double slotWidth = SlotWidth();
    const QVector<FilmSlot> cells = FilmSlots(_viewStart, _framesPerPx, TimelineWidth(), slotWidth, first, last);
    const double y = top + (kFilmHeight - kThumbHeight) / 2.0;
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    for (const FilmSlot& slot : cells)
    {
        const QRectF cell(_header + slot.x0 + 1, y, slotWidth - 2, kThumbHeight);
        const QImage thumb = _thumbnails->Thumb(slot.frame);
        if (!thumb.isNull())
            p.drawImage(cell, thumb);
        else
            p.fillRect(cell, theme::kSunk);  // not here yet (no text: shaping 40 labels doubled a repaint)
        if (slot.frame == _cardFrame)
        {
            p.setPen(QPen(theme::kAccent, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawRect(cell.adjusted(0.75, 0.75, -0.75, -0.75));
        }
    }
    // The hover position: a quiet line through the lanes and the strip
    if (_hoverX >= 0 && _drag == Drag::None)
    {
        p.setClipRect(QRectF(_header, kRuler, width() - _header, height() - kRuler));
        p.setPen(QPen(theme::Alpha(theme::kText, 110), 1, Qt::DotLine));
        const double x = std::round(_hoverX) + 0.5;
        p.drawLine(QPointF(x, kRuler), QPointF(x, height()));
    }
    p.restore();
    // What the strip shows now is what it asks for: the pointer's neighbourhood first, else the playhead's
    const double focus = _hoverX >= 0 ? _hoverX - _header : XOf(static_cast<double>(_session.GetPosition().frame)) - _header;
    _thumbnails->Want(FilmOrder(cells, focus));
}

void TimelineView::PaintInputs(QPainter& p)
{
    if (_inputRows.isEmpty())
        return;
    const double top = InputTop();
    const double h = InputHeight();
    const QVector<InputSpan>& spans = _session.InputSpans();
    const Position& pos = _session.GetPosition();
    p.save();
    p.setClipping(false);
    p.fillRect(QRectF(0, top, width(), h), theme::kPanel);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, top + 0.5), QPointF(width(), top + 0.5));
    // The title and the rows' names in the tree's column (one branch, no tree: over the left edge of the track)
    const double labelWidth = _header > 0 ? _header - 20 : 96;
    QFont title = theme::Ui(10, QFont::DemiBold);
    title.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
    p.setFont(title);
    p.setPen(theme::kDim);
    p.drawText(QRectF(14, top, labelWidth, kInputTitle), Qt::AlignVCenter | Qt::AlignLeft,
               _session.InputsCut() ? QStringLiteral("INPUT  (first %1 holds)").arg(spans.size()) : QStringLiteral("INPUT"));
    const QFont label = theme::Mono(10);
    const QFontMetricsF labelMetrics(label);
    for (int r = 0; r < _inputRows.size(); ++r)
    {
        const InputRow& row = _inputRows[r];
        const double y = top + kInputTitle + r * kInputRow;
        if (r % 2 == 1)
            p.fillRect(QRectF(_header, y, width() - _header, kInputRow), theme::kGrid);
        p.setFont(label);
        p.setPen(row.others ? theme::kDim2 : theme::kText);
        p.drawText(QRectF(20, y, labelWidth - 6, kInputRow), Qt::AlignVCenter | Qt::AlignLeft,
                   labelMetrics.elidedText(row.label, Qt::ElideRight, labelWidth - 6));
    }
    // The clips: a press to its release, a hold that lasts to the lineage's end runs to it
    p.setClipRect(QRectF(_header, top + 1, width() - _header, h - 1));
    p.setRenderHint(QPainter::Antialiasing, true);
    const double xMin = _header - 4;
    const double xMax = width() + 4;
    const QFont clipFont = theme::Mono(8.5, QFont::DemiBold);
    const QFontMetricsF clipMetrics(clipFont);
    for (int r = 0; r < _inputRows.size(); ++r)
    {
        const InputRow& row = _inputRows[r];
        const double y = top + kInputTitle + r * kInputRow + 2;
        for (int index : row.spans)
        {
            const InputSpan& s = spans[index];
            const double x0 = XOf(static_cast<double>(s.from));
            const double end = s.held ? static_cast<double>(std::max(pos.end, s.from + 1)) : static_cast<double>(s.to);
            const double x1 = std::max(x0 + 2, XOf(end));
            if (x1 < xMin || x0 > xMax)
                continue;
            QColor color = s.device == QLatin1String("keyboard") ? theme::kAccent : theme::kBranchFork;
            if (row.others)
                color.setAlphaF(0.6);
            if (index == _inputHover)
                color = color.lighter(130);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            const QRectF clip(std::max(x0, xMin), y, std::min(x1, xMax) - std::max(x0, xMin), kInputRow - 4);
            p.drawRoundedRect(clip, 2, 2);
            // Its name inside when it fits (the merged row: each clip says which control it is)
            const QString name = row.others ? s.device + QLatin1Char(' ') + s.control : s.control;
            if (clip.width() > clipMetrics.horizontalAdvance(name) + 8)
            {
                p.setFont(clipFont);
                p.setPen(theme::kOnAccent);
                p.drawText(clip.adjusted(4, 0, -2, 0), Qt::AlignVCenter | Qt::AlignLeft, name);
            }
        }
    }
    p.restore();
}

int TimelineView::InputHit(const QPointF& at) const
{
    if (_inputRows.isEmpty() || at.x() < _header)
        return -1;
    const double rowY = at.y() - InputTop() - kInputTitle;
    if (rowY < 0 || at.y() >= FilmTop())
        return -1;
    const int r = static_cast<int>(rowY / kInputRow);
    if (r >= _inputRows.size())
        return -1;
    const QVector<InputSpan>& spans = _session.InputSpans();
    const double frame = FrameAt(at.x());
    const double slack = 3 * _framesPerPx;  // a short hold is at least a few pixels wide to point at
    for (int index : _inputRows[r].spans)
    {
        const InputSpan& s = spans[index];
        const double end = s.held ? static_cast<double>(_session.GetPosition().end) : static_cast<double>(s.to);
        if (frame >= static_cast<double>(s.from) - slack && frame <= std::max(end, static_cast<double>(s.from)) + slack)
            return index;
    }
    return -1;
}

QString TimelineView::InputHoldText(int span) const
{
    const QVector<InputSpan>& spans = _session.InputSpans();
    if (span < 0 || span >= spans.size())
        return {};
    const InputSpan& s = spans[span];
    const QString from = QStringLiteral("%1:%2").arg(s.from).arg(s.fromT);
    if (s.held)
        return QStringLiteral("%1 %2   %3 .. (held)").arg(s.device, s.control, from);
    return QStringLiteral("%1 %2   %3 .. %4:%5   %6 fr")
        .arg(s.device, s.control, from)
        .arg(s.to)
        .arg(s.toT)
        .arg(s.to - s.from);
}

void TimelineView::PaintHoverCard(QPainter& p)
{
    if (_thumbnails == nullptr || _cardFrame < 0 || _hoverX < 0 || _drag != Drag::None)
        return;
    // The strip's thumbnail under the pointer, enlarged; nothing while that cell is still empty
    const QImage image = _thumbnails->Thumb(_cardFrame);
    if (image.isNull())
        return;
    const double pictureHeight = 132;
    const double pictureWidth = std::round(pictureHeight * (SlotWidth() - 2) / kThumbHeight);
    const QRectF card(std::clamp(_hoverX - pictureWidth / 2 - 6, _header + 2, width() - pictureWidth - 14),
                      std::max<double>(kRuler + 2, FilmTop() - pictureHeight - 38), pictureWidth + 12, pictureHeight + 34);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(theme::kLine2, 1));
    p.setBrush(theme::kPanel2);
    p.drawRoundedRect(card, 6, 6);
    const QRectF picture(card.left() + 6, card.top() + 6, pictureWidth, pictureHeight);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawImage(picture, image);
    const Position& pos = _session.GetPosition();
    p.setFont(theme::Mono(11));
    p.setPen(theme::kText);
    p.drawText(QRectF(card.left() + 8, picture.bottom() + 2, card.width() - 16, 24), Qt::AlignVCenter | Qt::AlignLeft,
               QStringLiteral("F %1").arg(theme::Grouped(_cardFrame)));
    p.setPen(theme::kDim);
    p.drawText(QRectF(card.left() + 8, picture.bottom() + 2, card.width() - 16, 24), Qt::AlignVCenter | Qt::AlignRight,
               theme::Time(_cardFrame, pos.fps));
    p.restore();
}

void TimelineView::HoverAt(const QPointF& at)
{
    if (_thumbnails == nullptr)
        return;
    // Only the filmstrip answers the pointer (owner, 2026-12-03: no preview over the branch lanes): the card enlarges
    // the cell's thumbnail, it asks the emulator for nothing
    qint64 first = 0;
    qint64 last = -1;
    qint64 cell = -1;
    if (at.x() >= _header && at.y() >= FilmTop() && at.y() < height() && _session.PastFrames(first, last))
        for (const FilmSlot& slot : FilmSlots(_viewStart, _framesPerPx, TimelineWidth(), SlotWidth(), first, last))
            if (at.x() - _header >= slot.x0 && at.x() - _header < slot.x1)
            {
                cell = slot.frame;
                break;
            }
    const double x = cell >= 0 ? at.x() : -1;
    if (x == _hoverX && cell == _cardFrame)
        return;
    _hoverX = x;
    _cardFrame = cell;
    update();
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
        if (const int mark = MarkHit(help->pos()); mark >= 0)
        {
            const studio::Mark& m = _session.Marks()[mark];
            QString text = QStringLiteral("<b>%1</b><br>%2 · F %3")
                               .arg(m.label.toHtmlEscaped(), theme::Time(m.frame, _session.GetPosition().fps))
                               .arg(m.frame);
            if (!m.tags.isEmpty())
                text += QStringLiteral("<br>%1").arg(m.tags.join(QStringLiteral(", ")).toHtmlEscaped());
            if (!m.note.isEmpty())
                text += QStringLiteral("<br><i>%1</i>").arg(m.note.toHtmlEscaped());
            QToolTip::showText(help->globalPos(), text, this);
            return true;
        }
        const int lane = LaneAt(help->pos().y());
        if (lane >= 0)
        {
            const Lane& l = _session.Lanes()[lane];
            const Branch& b = _session.Branches()[l.branch];
            const double fps = _session.GetPosition().fps;
            QString text = QStringLiteral("<b>%1</b><br>").arg(DisplayName(b.name).toHtmlEscaped());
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
            SelectBranch(b.id);
            if (!b.active)
                _session.SwitchBranch(b.id);
        }
        return;
    }
    // A mark: the playhead goes there (on its branch)
    if (const int mark = MarkHit(at); mark >= 0)
    {
        const studio::Mark& m = _session.Marks()[mark];
        const int markLane = LaneOfBranch(m.branch);
        if (markLane >= 0 && !_session.Branches()[_session.Lanes()[markLane].branch].active &&
            !_session.Branches()[_session.Lanes()[markLane].branch].onLineage)
            _session.SwitchBranch(m.branch, m.frame);
        else
            _session.MoveTo(m.frame);
        return;
    }
    const qint64 frame = std::llround(FrameAt(at.x()));
    if (lane >= 0)
    {
        const Lane& l = _session.Lanes()[lane];
        const Branch& b = _session.Branches()[l.branch];
        if (frame >= l.start && frame <= l.end)
            SelectBranch(b.id);
        if (!b.active && frame >= l.start && frame <= l.end)
        {
            _session.SwitchBranch(b.id, frame);
            return;
        }
    }
    _drag = Drag::Scrub;
    _session.MoveTo(frame);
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
        _session.MoveTo(std::llround(FrameAt(std::max<double>(_header, at.x()))));
        return;
    }
    const int lane = LaneAt(at.y());
    if (lane != _hoverLane)
    {
        _hoverLane = lane;
        update();
    }
    const int hold = InputHit(at);
    if (hold != _inputHover)
    {
        _inputHover = hold;
        if (hold >= 0)
            QToolTip::showText(event->globalPosition().toPoint(), InputHoldText(hold), this);
        else
            QToolTip::hideText();
        update();
    }
    HoverAt(at);
}

void TimelineView::mouseReleaseEvent(QMouseEvent* event)
{
    const bool click = _drag == Drag::Pan && !_panMoved && event->button() == Qt::RightButton;
    if (_drag == Drag::Pan)
        unsetCursor();
    if (_drag == Drag::Scroll)
        update();
    _drag = Drag::None;
    // A right click without a drag on the ruler: what its labels show; on the lanes: the marks
    if (click && _pressAt.x() < _header && _pressAt.y() >= kLanesTop && LaneAt(_pressAt.y()) >= 0)
    {
        const int branchId = _session.Branches()[_session.Lanes()[LaneAt(_pressAt.y())].branch].id;
        SelectBranch(branchId);
        BranchMenu(event->globalPosition().toPoint(), branchId);
    }
    else if (click && _pressAt.y() < kRuler && _pressAt.x() >= _header)
        RulerMenu(event->globalPosition().toPoint());
    else if (click && _pressAt.x() >= _header && _session.GetPosition().history)
        MarkMenu(event->globalPosition().toPoint(), MarkHit(_pressAt));
}

int TimelineView::LaneOfBranch(int branchId) const
{
    const QVector<Lane>& lanes = _session.Lanes();
    for (int i = 0; i < lanes.size(); ++i)
        if (_session.Branches()[lanes[i].branch].id == branchId)
            return i;
    return -1;
}

int TimelineView::MarkHit(const QPointF& at) const
{
    if (at.x() < _header || at.y() < kLanesTop || at.y() >= LanesBottom())
        return -1;
    const QVector<studio::Mark>& marks = _session.Marks();
    int best = -1;
    double bestDx = 7.0;  // the flag's reach
    for (int i = 0; i < marks.size(); ++i)
    {
        const int lane = LaneOfBranch(marks[i].branch);
        if (lane < 0)
            continue;
        const double y = LaneY(lane);
        if (at.y() < y || at.y() >= y + kLaneHeight)
            continue;
        const double dx = std::abs(at.x() - XOf(static_cast<double>(marks[i].frame)));
        if (dx < bestDx)
        {
            bestDx = dx;
            best = i;
        }
    }
    return best;
}

void TimelineView::PaintMarks(QPainter& p)
{
    const QVector<studio::Mark>& marks = _session.Marks();
    if (marks.isEmpty())
        return;
    p.save();
    p.setClipRect(QRectF(_header, kLanesTop - 4, width() - _header, LanesBottom() - kLanesTop + 4));
    p.setRenderHint(QPainter::Antialiasing, true);
    const QFont font = theme::Ui(11, QFont::Medium);
    const QFontMetricsF metrics(font);
    p.setFont(font);
    for (int i = 0; i < marks.size(); ++i)
    {
        const studio::Mark& m = marks[i];
        const int lane = LaneOfBranch(m.branch);
        if (lane < 0)
            continue;
        const double x = std::round(XOf(static_cast<double>(m.frame))) + 0.5;
        if (x < _header - 8 || x > width() + 8)
            continue;
        const double top = LaneY(lane) + 2;
        const double bottom = LaneY(lane) + kLaneHeight - 2;
        if (bottom < kLanesTop || top > LanesBottom())
            continue;
        const QColor color = m.color >= 0 ? theme::TagColor(m.color) : theme::kText;
        // The staff through the lane and a pennant at its top
        p.setPen(QPen(color, 1.5));
        p.drawLine(QPointF(x, top), QPointF(x, bottom));
        QPainterPath flag;
        flag.moveTo(x, top);
        flag.lineTo(x + 9, top + 3.5);
        flag.lineTo(x, top + 7);
        flag.closeSubpath();
        p.setPen(QPen(theme::Alpha(theme::kCanvas, 200), 1));
        p.setBrush(color);
        p.drawPath(flag);
        // The name when the next mark on the lane leaves room for it
        double room = width() - x;
        for (int j = i + 1; j < marks.size(); ++j)
            if (marks[j].branch == m.branch)
            {
                room = XOf(static_cast<double>(marks[j].frame)) - x;
                break;
            }
        const double textWidth = metrics.horizontalAdvance(m.label);
        if (room > textWidth + 20)
        {
            const QRectF plate(x + 11, top - 1, textWidth + 8, 15);
            p.setPen(Qt::NoPen);
            p.setBrush(theme::Alpha(theme::kBg, 210));
            p.drawRoundedRect(plate, 3, 3);
            p.setPen(theme::kText);
            p.drawText(plate.adjusted(4, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, m.label);
        }
    }
    p.restore();
}

void TimelineView::MarkMenu(const QPoint& global, int mark)
{
    QMenu menu(this);
    const Position& pos = _session.GetPosition();
    const int here = _session.MarkAt(pos.frame, _session.BranchHolding(pos.frame));
    if (mark >= 0)
    {
        const studio::Mark m = _session.Marks()[mark];
        QAction* title = menu.addAction(m.label);
        title->setEnabled(false);
        menu.addAction(QStringLiteral("Rename…"), this, [this, m] {
            bool ok = false;
            const QString name = QInputDialog::getText(this, QStringLiteral("Rename mark"), QStringLiteral("Name"),
                                                       QLineEdit::Normal, m.label, &ok)
                                     .trimmed();
            if (ok)
                _session.RenameMark(m.label, name);
        });
        menu.addAction(QStringLiteral("Tags…"), this, [this, m, at = global] {
            TagPopup::Open(this, at, QStringLiteral("Tags of mark \"%1\"").arg(m.label), m.tags, kMarkTags,
                           [this, label = m.label](const QStringList& tags) { _session.SetMarkTags(label, tags); });
        });
        QMenu* color = menu.addMenu(QStringLiteral("Color"));
        PalettePicker::AddTo(color, m.color, [this, label = m.label, &menu](int index) {
            _session.SetMarkColor(label, index);
            menu.close();
        });
        menu.addAction(QStringLiteral("Delete mark"), this, [this, label = m.label] { _session.DeleteMark(label); });
        menu.addSeparator();
    }
    if (here >= 0)
        menu.addAction(QStringLiteral("Remove mark at playhead"), QKeySequence(Qt::Key_M), this,
                       [this] { _session.ToggleMarkHere(); });
    else
        menu.addAction(QStringLiteral("Add mark at playhead"), QKeySequence(Qt::Key_M), this,
                       [this] { _session.AddMarkHere(); });
    menu.exec(global);
}

void TimelineView::SelectBranch(int branchId)
{
    if (branchId == _selectedBranch)
        return;
    _selectedBranch = branchId;
    update();
}

int TimelineView::DeleteTarget() const
{
    const QVector<Branch>& rows = _session.Branches();
    if (_selectedBranch >= 0 &&
        std::any_of(rows.begin(), rows.end(), [this](const Branch& b) { return b.id == _selectedBranch; }))
        return _selectedBranch;
    const auto active = std::find_if(rows.begin(), rows.end(), [](const Branch& b) { return b.active; });
    return active != rows.end() ? active->id : -1;
}

void TimelineView::DeleteSelectedBranch()
{
    if (const int target = DeleteTarget(); target >= 0)
        ConfirmDelete(target);
}

QString TimelineView::DeleteQuestion(int branchId) const
{
    const QVector<int> subtree = _session.Subtree(branchId);
    if (subtree.isEmpty())
        return {};
    const QVector<Branch>& rows = _session.Branches();
    const Branch& b = rows[subtree.first()];
    auto nameOf = [](const Branch& branch) {
        return DisplayName(branch.name);
    };
    if (b.parent < 0)
    {
        const Position& pos = _session.GetPosition();
        return QStringLiteral("Delete \"main\": the whole history goes (%1 branches, %2 frames)%3. The machine stays "
                              "where it is; Record starts a new recording.\n\nThis cannot be undone.")
            .arg(std::max<qsizetype>(1, rows.size()))
            .arg(theme::Grouped(pos.valid ? pos.end - pos.first : b.length))
            .arg(_session.Recording() ? QStringLiteral(", the recording stops") : QString());
    }
    qint64 frames = 0;
    int pinned = 0;
    for (int i : subtree)
    {
        frames += rows[i].length;
        pinned += rows[i].pinned ? 1 : 0;
    }
    QString text = QStringLiteral("Delete branch \"%1\"").arg(nameOf(b));
    if (subtree.size() == 2)
        text += QStringLiteral(" and the branch forked from it");
    else if (subtree.size() > 2)
        text += QStringLiteral(" and the %1 branches forked from it").arg(subtree.size() - 1);
    text += QStringLiteral(" (%1 frames)?").arg(theme::Grouped(frames));
    if (pinned > 0)
        text += pinned == 1 ? QStringLiteral(" One of them is pinned.") : QStringLiteral(" %1 of them are pinned.").arg(pinned);
    if (b.active || b.onLineage)
    {
        const auto parent = std::find_if(rows.begin(), rows.end(), [&](const Branch& r) { return r.id == b.parent; });
        text += QStringLiteral(" The machine first goes back to \"%1\" at frame %2.")
                    .arg(parent != rows.end() ? nameOf(*parent) : QStringLiteral("main"))
                    .arg(b.forkFrame);
    }
    return text + QStringLiteral("\n\nThis cannot be undone.");
}

void TimelineView::ConfirmDelete(int branchId)
{
    const QString question = DeleteQuestion(branchId);
    if (question.isEmpty())
        return;
    const bool trunk = _session.Subtree(branchId).isEmpty() ||
                       _session.Branches()[_session.Subtree(branchId).first()].parent < 0;
    QMessageBox box(QMessageBox::Warning, trunk ? QStringLiteral("Clear the history") : QStringLiteral("Delete branch"),
                    question, QMessageBox::Cancel, this);
    QPushButton* yes = box.addButton(trunk ? QStringLiteral("Clear history") : QStringLiteral("Delete"),
                                     QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() == yes)
        _session.DeleteBranch(branchId);
}

void TimelineView::BranchMenu(const QPoint& global, int branchId)
{
    const QVector<int> subtree = _session.Subtree(branchId);
    if (subtree.isEmpty())
        return;
    const Branch b = _session.Branches()[subtree.first()];
    QMenu menu(this);
    QAction* title = menu.addAction(DisplayName(b.name));
    title->setEnabled(false);
    menu.addSeparator();
    QAction* go = menu.addAction(QStringLiteral("Switch to"), this, [this, id = b.id] { _session.SwitchBranch(id); });
    go->setEnabled(!b.active);
    menu.addSeparator();
    menu.addAction(QStringLiteral("Rename…"), this, [this, id = b.id, name = DisplayName(b.name)] {
        bool ok = false;
        const QString text = QInputDialog::getText(this, QStringLiteral("Rename branch"), QStringLiteral("Name"),
                                                   QLineEdit::Normal, name, &ok)
                                 .trimmed();
        if (ok && !text.isEmpty() && text != name)
            _session.RenameBranch(id, text);
    });
    menu.addAction(QStringLiteral("Tags…"), this, [this, id = b.id, tags = b.tags, name = b.name, at = global] {
        TagPopup::Open(this, at, QStringLiteral("Tags of \"%1\"").arg(DisplayName(name)), tags, 0,
                       [this, id](const QStringList& list) { _session.SetBranchTags(id, list); });
    });
    menu.addAction(QStringLiteral("Note…"), this, [this, id = b.id, note = b.note] {
        bool ok = false;
        const QString text = QInputDialog::getMultiLineText(this, QStringLiteral("Branch note"), QStringLiteral("Note"),
                                                            note, &ok);
        if (ok && text != note)
            _session.SetBranchNote(id, text);
    });
    QMenu* color = menu.addMenu(QStringLiteral("Color"));
    PalettePicker::AddTo(color, b.color, [this, id = b.id, &menu](int index) {
        _session.SetBranchColor(id, index);
        menu.close();
    });
    menu.addAction(b.pinned ? QStringLiteral("Unpin") : QStringLiteral("Pin (kept by prune)"), this,
                   [this, id = b.id, pinned = b.pinned] { _session.SetBranchPinned(id, !pinned); });
    menu.addSeparator();
    menu.addAction(b.parent < 0 ? QStringLiteral("Delete main (clear history)…")
                                : (subtree.size() > 1 ? QStringLiteral("Delete with %1 fork%2…")
                                                            .arg(subtree.size() - 1)
                                                            .arg(subtree.size() > 2 ? "s" : "")
                                                      : QStringLiteral("Delete…")),
                   QKeySequence(Qt::Key_Delete), this, [this, id = b.id] { ConfirmDelete(id); });
    menu.exec(global);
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
    HoverAt(QPointF(-1, -1));
    if (_hoverLane != -1 || _inputHover != -1)
    {
        _hoverLane = -1;
        _inputHover = -1;
        update();
    }
}

/// endregion </Input>

}  // namespace studio
