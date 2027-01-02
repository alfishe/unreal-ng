#include "widgets/timelineview.h"

#include "emulator/video/displaygeometry.h"
#include "model/activity.h"
#include "model/causechain.h"
#include "model/finder.h"
#include "model/memorymap.h"
#include "model/session.h"
#include "model/thumbnails.h"
#include "model/watches.h"
#include "widgets/palettepicker.h"
#include "widgets/prunedialog.h"
#include "widgets/tageditor.h"
#include "widgets/theme.h"
#include "widgets/watchdialog.h"

#include <QCursor>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QInputDialog>
#include <QJsonArray>
#include <QLinearGradient>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>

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

TimelineView::TimelineView(Session& session, Thumbnails* thumbnails, Activity* activity, QWidget* parent)
    : QWidget(parent), _session(session), _activity(activity), _thumbnails(thumbnails)
{
    if (_thumbnails != nullptr)
        connect(_thumbnails, &Thumbnails::changed, this, qOverload<>(&QWidget::update));
    LoadBlockSettings();
    UpdateHeader();  // expanded from the settings: the column is there before the session's next change
    if (_activity != nullptr)
    {
        connect(_activity, &Activity::changed, this, [this] {
            updateGeometry();
            ScrollBlocksTo(_blocksScroll);
            BlocksChanged();
            NoteBlocksHeight();
        });
        // The counters follow the window: a zoom or a pan asks for its buckets once it settles
        connect(this, &TimelineView::viewChanged, this, &TimelineView::WantActivity);
    }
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
            BlocksChanged();
        }
        if (changes & Session::kBranchesChange)
            OnBranches();
        if (changes & (Session::kBranchesChange | Session::kAttachedChange | Session::kRunStateChange))
            WantActivity();
        if (changes & (Session::kMarksChange | Session::kBarriersChange))
            update();
        if (changes & (Session::kInputsChange | Session::kAttachedChange))
        {
            const int rowsBefore = static_cast<int>(_inputRows.size());
            _inputRows = InputRows(_session.InputSpans(), kInputRows);
            _inputHover = -1;
            if (_inputRows.size() != rowsBefore)
            {
                ScrollBlocksTo(_blocksScroll);  // the blocks lost or gained room
                updateGeometry();
                NoteBlocksHeight();
            }
            BlocksChanged();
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
    // Room for up to 8 lanes (5 expanded); more scroll; expanded, the blocks as tall as they are, within reason
    if (!_expanded)
        return {1200, static_cast<int>(kLanesTop) + std::min(lanes, 8) * kLaneHeight + 60 + (_thumbnails ? kFilmBig : 0)};
    return {1200, static_cast<int>(kLanesTop) + std::min(lanes, kMaxLanesExpanded) * kLaneHeight + 8 +
                      (_thumbnails ? kFilmHeight : 0) + static_cast<int>(std::min(BlocksContentHeight(), 420.0))};
}

QSize TimelineView::minimumSizeHint() const
{
    return {static_cast<int>(_header) + 200,
            static_cast<int>(kLanesTop) + kLaneHeight * 2 + 20 + static_cast<int>(FilmHeight()) +
                (_expanded ? kBlockTitle * 2 : 0)};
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
    // Collapsed: the lanes take the room above the filmstrip at the bottom; expanded: as tall as the lanes (at most
    // kMaxLanesExpanded, more scroll), the filmstrip and the blocks under them
    const double bottom = height() - FilmHeight();
    if (!_expanded)
        return bottom;
    const int lanes = std::max(1, static_cast<int>(_session.Lanes().size()));
    const double lanesHeight = std::min(lanes, kMaxLanesExpanded) * kLaneHeight + 8;
    return std::min(bottom, kLanesTop + lanesHeight);
}

double TimelineView::FilmTop() const
{
    return LanesBottom();
}

double TimelineView::FilmHeight() const
{
    return _thumbnails == nullptr ? 0 : (_expanded ? kFilmHeight : kFilmBig);
}

double TimelineView::ThumbHeight() const
{
    return _expanded ? kThumbHeight : kThumbBig;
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

TimelineView::HorizontalScroll TimelineView::GetHorizontalScroll() const
{
    HorizontalScroll scroll;
    if (!_session.GetPosition().valid)
        return scroll;
    const auto [first, end] = HistorySpan();
    scroll.visible = TimelineWidth() * _framesPerPx;
    scroll.lo = first - scroll.visible * kOverscroll;
    scroll.hi = std::max(scroll.lo, end + scroll.visible * kOverscroll - scroll.visible);
    scroll.start = _viewStart;
    scroll.first = first;
    scroll.end = end;
    scroll.header = _header;
    return scroll;
}

void TimelineView::ScrollToFrame(double start)
{
    _autoFit = false;
    _viewStart = start;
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
        return _expanded ? kBlockHeader : 0;
    // Expanded: the blocks' titles and row names need the column
    const double least = _expanded ? kBlockHeader : 0;
    const QFontMetricsF nameMetrics(theme::Ui(12.5, QFont::DemiBold));
    const QFontMetricsF lengthMetrics(theme::Mono(10.5));
    if (lanes.size() == 1)
    {
        // One branch: no tree, just the disclosure and its name (icon, name, pin), as narrow as that
        const Branch& b = rows[lanes.first().branch];
        const QString name = DisplayName(b.name);
        return std::max(least, std::ceil(30 + kColorBar + 3 + 21 + nameMetrics.horizontalAdvance(name) +
                                         (b.pinned ? 16 : 0) + 12));
    }
    double widest = 0;
    for (const Lane& lane : lanes)
    {
        const Branch& b = rows[lane.branch];
        const QString name = DisplayName(b.name);
        const double w = 20 + lane.depth * 18 + 12 + kColorBar + 3 + 21 + nameMetrics.horizontalAdvance(name) + (b.pinned ? 16 : 0) +
                         8 + lengthMetrics.horizontalAdvance(QStringLiteral("%1 fr").arg(theme::Grouped(b.length))) +
                         12;
        widest = std::max(widest, w);
    }
    return std::clamp(std::max(least, std::ceil(widest)), 150.0, static_cast<double>(kHeader));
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
    BlocksChanged();
}

void TimelineView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    ScrollTo(_scrollY);
    ScrollBlocksTo(_blocksScroll);
    WantActivity();
    if (_autoFit)
        Refit();
    else
        ClampView();
}

/// region <Painting>

void TimelineView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    // The filmstrip and the blocks fill their own background: the rest only (a second fill of most of the widget
    // was a tenth of a repaint, R7a)
    if (_thumbnails == nullptr)
        p.fillRect(rect(), theme::kBg);
    else
    {
        p.fillRect(QRectF(0, 0, width(), FilmTop()), theme::kBg);
        if (!_expanded && BlocksTop() < height())
            p.fillRect(QRectF(0, BlocksTop(), width(), height() - BlocksTop()), theme::kBg);
    }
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
    PaintBarriers(p);
    PaintMarks(p);
    PaintFilmstrip(p);
    PaintBlocks(p);
    if (!pos.history)
        PaintEmpty(p, QStringLiteral("No history yet: record (R) to start one"));
    PaintPlayhead(p);
    p.restore();
    if (_header > 0)
        PaintHeader(p);
    // The Tracks button in the column's corner: expanded, and which blocks
    if (_header > 0)
    {
        const QRectF button = TracksButton();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(theme::kLine2, 1));
        p.setBrush(theme::kButton);
        p.drawRoundedRect(button, 4, 4);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setFont(theme::Ui(10.5, QFont::Medium));
        p.setPen(theme::kText);
        p.drawText(button.adjusted(7, 0, -16, 0), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("Tracks"));
        theme::DrawIcon(p, QStringLiteral("chevron-down"), QRectF(button.right() - 15, button.top(), 12, button.height()),
                        11, theme::kText);
    }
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
        const double indent = alone ? 18 : 20 + lane.depth * 18;
        // The active branch's row opens and closes the blocks (E): a button, not a bare glyph
        if (b.active)
            PaintToggle(p, QRectF(2, y + (kLaneHeight - 16) / 2.0, 16, 16), _expanded);
        // Tree guide: an elbow from the parent
        if (lane.depth > 0)
        {
            p.setPen(QPen(theme::kLine2, 1));
            const double gx = indent - 11;
            p.drawLine(QPointF(gx, y - kLaneHeight / 2.0 + 6), QPointF(gx, y + kLaneHeight / 2.0));
            p.drawLine(QPointF(gx, y + kLaneHeight / 2.0), QPointF(gx + 6, y + kLaneHeight / 2.0));
        }
        // No chevron for a branch with forks (no subtree collapse, owner 2026-12-04): the elbows draw the tree, and
        // the one chevron in the column is the blocks' disclosure
        double x = indent + 12;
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
    return std::round(ThumbHeight() * w / h) + 2;
}

void TimelineView::PaintFilmstrip(QPainter& p)
{
    if (_thumbnails == nullptr)
        return;
    const double top = FilmTop();
    p.save();
    p.setClipping(false);
    p.fillRect(QRectF(0, top, width(), FilmHeight()), theme::kPanel2);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, top + 0.5), QPointF(width(), top + 0.5));
    if (_header > 0)
    {
        QFont title = theme::Ui(10, QFont::DemiBold);
        title.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
        p.setFont(title);
        p.setPen(theme::kDim);
        p.drawText(QRectF(14, top + 6, _header - 28, 18), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("FILMSTRIP"));
        // The blocks' switch where the eye looks for it: under the strip's name
        const QRectF button = BlocksButton();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(_expanded ? theme::kAccent : theme::kLine2, 1));
        p.setBrush(_expanded ? theme::Alpha(theme::kAccent, theme::IsDark() ? 40 : 50) : theme::kButton);
        p.drawRoundedRect(button.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        p.setRenderHint(QPainter::Antialiasing, false);
        theme::DrawIcon(p, _expanded ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right"),
                        QRectF(button.left() + 4, button.top(), 14, button.height()), 12, theme::kText);
        p.setFont(theme::Ui(10.5, QFont::Medium));
        p.setPen(theme::kText);
        p.drawText(button.adjusted(20, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("Blocks"));
        const QString waiting = _thumbnails->Waiting();
        if (!waiting.isEmpty() && _session.GetPosition().history && FilmHeight() > 80)
        {
            p.setFont(theme::Ui(10.5));
            p.setPen(theme::kDim2);
            p.drawText(QRectF(14, top, _header - 28, FilmHeight() - 8), Qt::AlignBottom | Qt::AlignLeft,
                       QStringLiteral("waits: %1").arg(waiting));
        }
    }
    p.setClipRect(QRectF(_header, top + 1, width() - _header, FilmHeight() - 1));
    qint64 first = 0;
    qint64 last = -1;
    if (!_session.PastFrames(first, last))
    {
        p.restore();
        return;
    }
    const double slotWidth = SlotWidth();
    const QVector<FilmSlot> cells = FilmSlots(_viewStart, _framesPerPx, TimelineWidth(), slotWidth, first, last);
    const double y = top + (FilmHeight() - ThumbHeight()) / 2.0;
    // The strip ends where the lineage does, as every track (the last cell is cut there)
    const double endX = XOf(static_cast<double>(last + 1));
    p.setClipRect(QRectF(_header, top + 1, std::max(0.0, std::min<double>(width(), endX) - _header), FilmHeight() - 1));
    // Each picture scaled to its cell once and kept while it shows (scaling them all on every paint was a fifth of a
    // repaint, R7a); drawn on whole device pixels, so the copy is a plain blit
    const qreal dpr = p.device() != nullptr ? p.device()->devicePixelRatioF() : 1.0;
    QHash<qint64, ScaledThumb> shown;
    for (const FilmSlot& slot : cells)
    {
        const QRectF cell(_header + slot.x0 + 1, y, slotWidth - 2, ThumbHeight());
        const QImage thumb = _thumbnails->Thumb(slot.frame);
        if (!thumb.isNull())
        {
            const QSize device(static_cast<int>(std::lround(cell.width() * dpr)),
                               static_cast<int>(std::lround(cell.height() * dpr)));
            const auto it = _filmScaled.constFind(slot.frame);
            ScaledThumb scaled;
            if (it != _filmScaled.constEnd() && it->source == thumb.cacheKey() && it->image.size() == device &&
                it->image.devicePixelRatio() == dpr)
                scaled = *it;
            else
            {
                scaled.source = thumb.cacheKey();
                scaled.image = thumb.scaled(device, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                   .convertToFormat(QImage::Format_ARGB32_Premultiplied);
                scaled.image.setDevicePixelRatio(dpr);
            }
            shown.insert(slot.frame, scaled);
            p.drawImage(QPointF(std::round(cell.left() * dpr) / dpr, std::round(cell.top() * dpr) / dpr), scaled.image);
        }
        else
            p.fillRect(cell, theme::kSunk);  // not here yet (no text: shaping 40 labels doubled a repaint)
        if (slot.frame == _cardFrame)
        {
            p.setPen(QPen(theme::kAccent, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawRect(cell.adjusted(0.75, 0.75, -0.75, -0.75));
        }
    }
    _filmScaled = std::move(shown);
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
    QVector<qint64> want = FilmOrder(cells, focus);
    // Then the next page's (the one a play pages to): asked while the machine stands, so a page turn during a play
    // shows them at once; the machine is not held for them while it plays (owner, 2026-12-04)
    const double width = TimelineWidth();
    for (const FilmSlot& slot : FilmSlots(_viewStart + width * _framesPerPx, _framesPerPx, width, slotWidth, first, last))
        if (!want.contains(slot.frame))
            want.append(slot.frame);
    _thumbnails->Want(want);
}

void TimelineView::PaintInputs(QPainter& p, const QRectF& content)
{
    const QVector<InputSpan>& spans = _session.InputSpans();
    const Position& pos = _session.GetPosition();
    const double top = content.top();
    p.save();
    // The rows' names in the header column
    const double labelWidth = _header - 26;
    const QFont label = theme::Mono(10);
    const QFontMetricsF labelMetrics(label);
    for (int r = 0; r < _inputRows.size(); ++r)
    {
        const InputRow& row = _inputRows[r];
        const double y = top + r * kInputRow;
        if (r % 2 == 1)
            p.fillRect(QRectF(_header, y, width() - _header, kInputRow), theme::kGrid);
        p.setFont(label);
        p.setPen(row.others ? theme::kDim2 : theme::kText);
        p.drawText(QRectF(26, y, labelWidth, kInputRow), Qt::AlignVCenter | Qt::AlignLeft,
                   labelMetrics.elidedText(row.label, Qt::ElideRight, static_cast<int>(labelWidth)));
    }
    // The clips: a press to its release, a hold that lasts to the lineage's end runs to it
    p.setClipRect(QRectF(_header, top, width() - _header, content.height()), Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);
    const double xMin = _header - 4;
    const double xMax = width() + 4;
    const QFont clipFont = theme::Mono(8.5, QFont::DemiBold);
    const QFontMetricsF clipMetrics(clipFont);
    for (int r = 0; r < _inputRows.size(); ++r)
    {
        const InputRow& row = _inputRows[r];
        const double y = top + r * kInputRow + 2;
        // Holds that overlap (a chord, a key pressed while another is down) are one clip naming its controls, and so are
        // clips closer than a few pixels at this zoom (a word typed: "L O A D")
        QVector<InputRun> runs;
        for (const InputRun& run : InputRuns(spans, row, pos.end))
        {
            if (!runs.isEmpty() && XOf(static_cast<double>(run.from)) - XOf(static_cast<double>(runs.last().to)) < 4)
            {
                runs.last().to = std::max(runs.last().to, run.to);
                runs.last().spans += run.spans;
            }
            else
                runs.append(run);
        }
        for (const InputRun& run : runs)
        {
            const double x0 = XOf(static_cast<double>(run.from));
            const double x1 = std::max(x0 + 2, XOf(static_cast<double>(run.to)));
            if (x1 < xMin || x0 > xMax)
                continue;
            QColor color = row.device == QLatin1String("keyboard") ? theme::kAccent : theme::kBranchFork;
            if (row.others)
                color.setAlphaF(0.6f);
            if (run.spans.contains(_inputHover))
                color = color.lighter(130);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            const QRectF clip(std::max(x0, xMin), y, std::min(x1, xMax) - std::max(x0, xMin), kInputRow - 4);
            p.drawRoundedRect(clip, 2, 2);
            // Its controls inside when they fit (the merged row: with their devices)
            const QString name = InputRunLabel(spans, run, row.others);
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
    if (_inputRows.isEmpty() || at.x() < _header || !BlockDrawn(Block::Input) || BlockFolded(Block::Input))
        return -1;
    const QRectF block = BlockRect(Block::Input);
    const double rowY = at.y() - block.top() - kBlockTitle;
    if (rowY < 0 || at.y() >= block.bottom() || at.y() < BlocksTop())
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

QVector<int> TimelineView::InputHoldsAt(const QPointF& at) const
{
    // Every hold of the pointed row under the pointer (a chord: each of its controls)
    QVector<int> holds;
    const int hit = InputHit(at);
    if (hit < 0)
        return holds;
    const QVector<InputSpan>& spans = _session.InputSpans();
    const double frame = FrameAt(at.x());
    const double slack = 3 * _framesPerPx;
    for (const InputRow& row : _inputRows)
        if (row.spans.contains(hit))
            for (int index : row.spans)
            {
                const InputSpan& s = spans[index];
                const double end = s.held ? static_cast<double>(_session.GetPosition().end) : static_cast<double>(s.to);
                if (frame >= static_cast<double>(s.from) - slack &&
                    frame <= std::max(end, static_cast<double>(s.from)) + slack)
                    holds.append(index);
            }
    return holds;
}

QString TimelineView::InputTextAt(const QPointF& at) const
{
    QStringList lines;
    for (int index : InputHoldsAt(at))
        lines.append(InputHoldText(index));
    return lines.join(QLatin1Char('\n'));
}

bool TimelineView::FindKeyRead(int span)
{
    const QVector<InputSpan>& spans = _session.InputSpans();
    if (_finder == nullptr || span < 0 || span >= spans.size() || spans[span].device != QLatin1String("keyboard"))
        return false;
    const InputSpan& s = spans[span];
    // Find answers the first hit after the playhead: from just before the press (the press itself is the hit, with
    // the moment the program read the key)
    if (s.fromT > 0)
        _session.SeekExact(s.from, 0);
    else
        _session.SeekExact(std::max<qint64>(0, s.from - 1), 0);
    FindQuery query;
    query.kind = QStringLiteral("key");
    query.key = s.control;
    query.pressed = true;
    _finder->Find(query, Finder::Mode::Next);
    emit findRequested(query);
    return true;
}

void TimelineView::InputHoldMenu(const QPoint& global, const QPointF& at)
{
    const QVector<InputSpan>& spans = _session.InputSpans();
    QMenu menu(this);
    for (int index : InputHoldsAt(at))
    {
        const InputSpan& s = spans[index];
        // find-event's key search reads the ZX keyboard's journal only
        if (s.device != QLatin1String("keyboard") || _finder == nullptr)
            continue;
        menu.addAction(QStringLiteral("When was %1 read?  (pressed in F %2)").arg(s.control).arg(s.from), this,
                       [this, index] { FindKeyRead(index); });
    }
    if (!menu.isEmpty())
        menu.exec(global);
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
    const double pictureWidth = std::round(pictureHeight * (SlotWidth() - 2) / ThumbHeight());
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
    if (at.x() >= _header && at.y() >= FilmTop() && at.y() < FilmTop() + FilmHeight() && _session.PastFrames(first, last))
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

/// region <Blocks>

namespace
{
const char* const kBlockKeys[TimelineView::kBlockCount] = {"input", "phases", "find", "watches", "counters", "memory"};

/// The Memory map's colors per MemoryGrid::Kind (README §7.6): executed the text's (white on dark), written magenta,
/// read green
QColor MemoryKindColor(int kind)
{
    switch (kind)
    {
        case MemoryGrid::kExecuted:
            return theme::kText;
        case MemoryGrid::kWritten:
            return QColor(0xe8, 0x4f, 0xd8);
        default:
            return QColor(0x5f, 0xd3, 0x7b);
    }
}

const char* const kMemoryKindNames[MemoryGrid::kKinds] = {"executed", "written", "read"};

/// A phase's color: its first regime tag's (the phases read apart), quiet in both themes
QColor PhaseColor(const QStringList& tags)
{
    static const QHash<QString, QColor> colors{
        {QStringLiteral("tape"), QColor(0x3f, 0x8f, 0xc9)},  {QStringLiteral("disk"), QColor(0x5a, 0x9e, 0x8c)},
        {QStringLiteral("net"), QColor(0x7a, 0x8f, 0xd8)},   {QStringLiteral("sound"), QColor(0xc9, 0x7f, 0x3f)},
        {QStringLiteral("screen"), QColor(0xa8, 0x6f, 0xc9)}, {QStringLiteral("burst"), QColor(0xc9, 0x5a, 0x6a)},
        {QStringLiteral("halt"), QColor(0x6f, 0x8a, 0x5a)},  {QStringLiteral("paging"), QColor(0x9a, 0x8a, 0x4a)},
    };
    for (const QString& t : tags)
        if (const auto it = colors.find(t); it != colors.end())
            return it.value();
    return QColor(0x6a, 0x70, 0x78);
}

/// The regime tags only (input and a rare paging mark a phase but do not name it)
QString PhaseName(const QStringList& tags)
{
    QStringList regime;
    for (const QString& t : tags)
        if (t != QLatin1String("input"))
            regime.append(t);
    return regime.isEmpty() ? QStringLiteral("idle") : regime.join(QStringLiteral(" · "));
}

const QColor kCounterColors[] = {QColor(0xf0, 0xa8, 0x44), QColor(0x5f, 0xb8, 0xe8), QColor(0xe8, 0x6f, 0xd8),
                                 QColor(0x7f, 0xd3, 0x9b), QColor(0xc8, 0x9c, 0xf0), QColor(0xe8, 0x80, 0x70)};
}  // namespace

QString TimelineView::BlockName(Block block)
{
    switch (block)
    {
        case Block::Input:
            return QStringLiteral("Input");
        case Block::Phases:
            return QStringLiteral("Phases");
        case Block::Find:
            return QStringLiteral("Find");
        case Block::Watches:
            return QStringLiteral("Watches");
        case Block::Counters:
            return QStringLiteral("Counters");
        case Block::Memory:
            return QStringLiteral("Memory");
    }
    return {};
}

void TimelineView::SetMemoryMap(MemoryMap* memory)
{
    _memory = memory;
    if (_memory == nullptr)
        return;
    const QSettings settings;
    _memory->SetSpace(settings.value(QStringLiteral("timeline/memory/space"), QStringLiteral("auto")).toString());
    _memory->SetRows(settings.value(QStringLiteral("timeline/memory/rows"), 32).toInt());
    _memory->SetPageRows(settings.value(QStringLiteral("timeline/memory/pageRows"), 8).toInt());
    _memoryKinds = settings.value(QStringLiteral("timeline/memory/kinds"), 0x7).toUInt() & 0x7;
    connect(_memory, &MemoryMap::changed, this, [this] {
        updateGeometry();
        ScrollBlocksTo(_blocksScroll);
        BlocksChanged();
        NoteBlocksHeight();
    });
    connect(this, &TimelineView::viewChanged, this, &TimelineView::WantActivity);
    WantActivity();
}

void TimelineView::SetMemoryKinds(unsigned kinds)
{
    _memoryKinds = kinds & 0x7;
    QSettings().setValue(QStringLiteral("timeline/memory/kinds"), _memoryKinds);
    BlocksChanged();
}

void TimelineView::LoadBlockSettings()
{
    const QSettings settings;
    _expanded = settings.value(QStringLiteral("timeline/expanded"), false).toBool();
    for (int i = 0; i < kBlockCount; ++i)
    {
        const QString key = QStringLiteral("timeline/blocks/") + QLatin1String(kBlockKeys[i]);
        _blockShown[i] = settings.value(key + QStringLiteral("/shown"), _blockShown[i]).toBool();
        _blockFolded[i] = settings.value(key + QStringLiteral("/folded"), _blockFolded[i]).toBool();
    }
    _counters = settings.value(QStringLiteral("timeline/counters")).toStringList();
}

void TimelineView::NoteBlocksHeight()
{
    // The blocks' content grew or shrank (inputs, phases, counters came in): the height wanted with it
    const int height = _expanded ? static_cast<int>(BlocksContentHeight()) : 0;
    if (height == _blocksHeightNoted)
        return;
    _blocksHeightNoted = height;
    emit heightWanted();
}

void TimelineView::SetExpanded(bool expanded)
{
    if (expanded == _expanded)
        return;
    _expanded = expanded;
    QSettings().setValue(QStringLiteral("timeline/expanded"), expanded);
    _hoverX = -1;
    _cardFrame = -1;
    UpdateHeader();
    ScrollTo(_scrollY);
    ScrollBlocksTo(_blocksScroll);
    RevealActiveLane();
    WantActivity();
    updateGeometry();
    BlocksChanged();
    emit heightWanted();
}

bool TimelineView::BlockShown(Block block) const
{
    return _blockShown[static_cast<int>(block)];
}

bool TimelineView::BlockFolded(Block block) const
{
    return _blockFolded[static_cast<int>(block)];
}

void TimelineView::SetBlockShown(Block block, bool shown)
{
    const int i = static_cast<int>(block);
    if (_blockShown[i] == shown)
        return;
    _blockShown[i] = shown;
    QSettings().setValue(QStringLiteral("timeline/blocks/%1/shown").arg(QLatin1String(kBlockKeys[i])), shown);
    ScrollBlocksTo(_blocksScroll);
    WantActivity();
    updateGeometry();
    emit heightWanted();
    BlocksChanged();
}

void TimelineView::SetBlockFolded(Block block, bool folded)
{
    const int i = static_cast<int>(block);
    if (_blockFolded[i] == folded)
        return;
    _blockFolded[i] = folded;
    QSettings().setValue(QStringLiteral("timeline/blocks/%1/folded").arg(QLatin1String(kBlockKeys[i])), folded);
    ScrollBlocksTo(_blocksScroll);
    WantActivity();
    updateGeometry();
    emit heightWanted();
    BlocksChanged();
}

void TimelineView::SetCounters(const QStringList& ids)
{
    _counters = ids;
    QSettings().setValue(QStringLiteral("timeline/counters"), ids);
    ScrollBlocksTo(_blocksScroll);
    updateGeometry();
    BlocksChanged();
}

QStringList TimelineView::Counters() const
{
    if (!_counters.isEmpty() || _activity == nullptr)
        return _counters;
    return _activity->DefaultCounterIds();
}

bool TimelineView::BlockDrawn(Block block) const
{
    if (!_expanded || !BlockShown(block))
        return false;
    // Phases and counters come from Activity, the memory map from MemoryMap: no such blocks without them
    if (block == Block::Memory)
        return _memory != nullptr;
    if (block == Block::Find)
        return _finder != nullptr && (_finder->HasQuery() || (_why != nullptr && _why->HasChain()));
    if (block == Block::Watches)
        return _watches != nullptr && !_watches->List().isEmpty();
    return block == Block::Input || _activity != nullptr;
}

double TimelineView::BlocksTop() const
{
    return FilmTop() + FilmHeight();
}

double TimelineView::BlockContentHeight(Block block) const
{
    if (BlockFolded(block))
        return 0;
    switch (block)
    {
        case Block::Input:
            return _inputRows.isEmpty() ? kBlockEmpty : static_cast<double>(_inputRows.size()) * kInputRow + 4;
        case Block::Phases:
            return 4;  // the bar runs in the title's row, right of the title
        case Block::Find:
            return 2 * kFindRow + 4;
        case Block::Watches:
            return _watches != nullptr ? static_cast<double>(_watches->List().size()) * kWatchRow + 4 : 0;
        case Block::Counters:
        {
            const QStringList ids = Counters();
            return ids.isEmpty() ? kBlockEmpty : static_cast<double>(ids.size()) * kCounterRow + 4;
        }
        case Block::Memory:
        {
            const int rows = _memory != nullptr ? static_cast<int>(_memory->Grid().rows.size()) : 0;
            return rows == 0 ? kBlockEmpty : rows * MemoryRowHeight() + 4;
        }
    }
    return 0;
}

double TimelineView::MemoryRowHeight() const
{
    // About kMemoryHeight for the whole grid, at least 2 px a row (a long page list scrolls with the blocks)
    const int rows = _memory != nullptr ? static_cast<int>(_memory->Grid().rows.size()) : 0;
    return rows == 0 ? 0 : std::clamp(std::floor(static_cast<double>(kMemoryHeight) / rows), 2.0, 10.0);
}

double TimelineView::BlocksContentHeight() const
{
    double h = 0;
    for (int i = 0; i < kBlockCount; ++i)
        if (BlockDrawn(static_cast<Block>(i)))
            h += kBlockTitle + BlockContentHeight(static_cast<Block>(i));
    return h;
}

double TimelineView::MaxBlocksScroll() const
{
    return std::max(0.0, BlocksContentHeight() - (height() - BlocksTop()));
}

void TimelineView::ScrollBlocksTo(double y)
{
    const double clamped = std::clamp(y, 0.0, MaxBlocksScroll());
    if (clamped == _blocksScroll)
        return;
    _blocksScroll = clamped;
    update();
}

QRectF TimelineView::BlockRect(Block block) const
{
    if (!BlockDrawn(block))
        return {};
    double y = BlocksTop() - _blocksScroll;
    for (int i = 0; i < kBlockCount; ++i)
    {
        const auto b = static_cast<Block>(i);
        if (!BlockDrawn(b))
            continue;
        const double h = kBlockTitle + BlockContentHeight(b);
        if (b == block)
            return QRectF(0, y, width(), h);
        y += h;
    }
    return {};
}

int TimelineView::BlockTitleAt(const QPointF& at) const
{
    if (at.y() < BlocksTop())
        return -1;
    for (int i = 0; i < kBlockCount; ++i)
    {
        const QRectF r = BlockRect(static_cast<Block>(i));
        // The title is the header column's part of the row: right of it the Phases bar shares the row
        if (!r.isEmpty() && at.x() < _header && at.y() >= r.top() && at.y() < r.top() + kBlockTitle)
            return i;
    }
    return -1;
}

QRectF TimelineView::TracksButton() const
{
    return QRectF(_header - 74, 6, 64, 18);
}

QRectF TimelineView::BlocksButton() const
{
    return QRectF(12, FilmTop() + 28, 74, 20);
}

void TimelineView::PaintToggle(QPainter& p, const QRectF& r, bool open)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(open ? theme::kAccent : theme::kLine2, 1));
    p.setBrush(open ? theme::Alpha(theme::kAccent, theme::IsDark() ? 40 : 50) : theme::kButton);
    p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
    p.restore();
    theme::DrawIcon(p, open ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right"), r, 12, theme::kText);
}

QRectF TimelineView::Disclosure() const
{
    // The active branch's row, the chevron at its left edge
    const QVector<Lane>& lanes = _session.Lanes();
    for (int i = 0; i < lanes.size(); ++i)
        if (_session.Branches()[lanes[i].branch].active)
        {
            const double y = LaneY(i);
            if (y + kLaneHeight <= kLanesTop || y >= LanesBottom())
                return {};
            return QRectF(0, y, 20, kLaneHeight);
        }
    return {};
}

void TimelineView::WantActivity()
{
    if (_watches != nullptr)
        _watches->SetWanted(BlockDrawn(Block::Watches) && !BlockFolded(Block::Watches));
    if (_memory != nullptr)
    {
        if (BlockDrawn(Block::Memory) && !BlockFolded(Block::Memory) && width() > _header)
            _memory->Want(static_cast<qint64>(std::floor(FrameAt(_header))),
                          static_cast<qint64>(std::ceil(FrameAt(width()))), static_cast<int>(TimelineWidth() / 2));
        else
            _memory->Want(-1, -1, 0);
    }
    if (_activity == nullptr)
        return;
    const bool phases = BlockDrawn(Block::Phases) && !BlockFolded(Block::Phases);
    _activity->WantPhases(phases);
    if (BlockDrawn(Block::Counters) && !BlockFolded(Block::Counters) && width() > _header)
    {
        // The visible window at about one bucket per 3 px
        const auto from = static_cast<qint64>(std::floor(FrameAt(_header)));
        const auto to = static_cast<qint64>(std::ceil(FrameAt(width())));
        _activity->WantBuckets(from, to, static_cast<int>(TimelineWidth() / 3));
    }
    else
        _activity->WantBuckets(-1, -1, 0);
}

void TimelineView::TracksMenu(const QPoint& global)
{
    QMenu menu(this);
    QAction* expanded = menu.addAction(QStringLiteral("Expanded"));
    expanded->setCheckable(true);
    expanded->setChecked(_expanded);
    expanded->setShortcut(QKeySequence(Qt::Key_E));
    connect(expanded, &QAction::toggled, this, [this](bool on) { SetExpanded(on); });
    menu.addSeparator();
    for (int i = 0; i < kBlockCount; ++i)
    {
        const auto b = static_cast<Block>(i);
        if ((b == Block::Phases || b == Block::Counters) && _activity == nullptr)
            continue;
        if (b == Block::Memory && _memory == nullptr)
            continue;
        if ((b == Block::Find && _finder == nullptr) || (b == Block::Watches && _watches == nullptr))
            continue;
        QAction* shown = menu.addAction(BlockName(b));
        shown->setCheckable(true);
        shown->setChecked(BlockShown(b));
        // Showing a block shows the blocks
        connect(shown, &QAction::toggled, this, [this, b](bool on) {
            SetBlockShown(b, on);
            if (on)
                SetExpanded(true);
        });
    }
    if (_watches != nullptr)
    {
        menu.addSeparator();
        QAction* add = menu.addAction(QStringLiteral("Add watch…"), this, [this] { EditWatch(-1); });
        add->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_W));
        add->setEnabled(_watches->List().size() < Watches::kMaxWatches);
    }
    menu.exec(global);
}

void TimelineView::BlockMenu(const QPoint& global, Block block)
{
    QMenu menu(this);
    QAction* title = menu.addAction(BlockName(block));
    title->setEnabled(false);
    menu.addSeparator();
    menu.addAction(BlockFolded(block) ? QStringLiteral("Unfold") : QStringLiteral("Fold"), this,
                   [this, block] { SetBlockFolded(block, !BlockFolded(block)); });
    menu.addAction(QStringLiteral("Hide"), this, [this, block] { SetBlockShown(block, false); });
    if (block == Block::Counters && _activity != nullptr)
    {
        // Which counters: a check each, the device ones by the port map's names
        menu.addSeparator();
        const TimelineAnswer& answer = _activity->BucketAnswer();
        const QStringList chosen = Counters();
        QMenu* devices = nullptr;
        for (const CounterDef& c : CounterCatalog(answer.devices))
        {
            const bool perDevice = c.id.contains(QLatin1Char(':'));
            if (perDevice && devices == nullptr)
                devices = menu.addMenu(QStringLiteral("Per device"));
            QAction* a = (perDevice ? devices : &menu)->addAction(c.title);
            a->setCheckable(true);
            a->setChecked(chosen.contains(c.id));
            connect(a, &QAction::toggled, this, [this, id = c.id](bool on) {
                QStringList ids = Counters();
                ids.removeAll(id);
                if (on)
                    ids.append(id);
                SetCounters(ids);
            });
        }
        menu.addAction(QStringLiteral("Default set"), this, [this] { SetCounters({}); });
    }
    if (block == Block::Memory && _memory != nullptr)
        MemoryMenu(menu);
    if (block == Block::Watches && _watches != nullptr)
    {
        menu.addSeparator();
        menu.addAction(QStringLiteral("Add watch…"), this, [this] { EditWatch(-1); })
            ->setEnabled(_watches->List().size() < Watches::kMaxWatches);
    }
    menu.exec(global);
}

void TimelineView::MemoryMenu(QMenu& menu)
{
    // The space, the bands, the kinds drawn
    menu.addSeparator();
    QMenu* space = menu.addMenu(QStringLiteral("Address space"));
    const struct
    {
        const char* id;
        const char* title;
    } spaces[] = {{"auto", "Automatic (CPU when mapped)"}, {"cpu", "CPU 64K"}, {"ram", "Physical pages"}};
    for (const auto& s : spaces)
    {
        QAction* a = space->addAction(QLatin1String(s.title));
        a->setCheckable(true);
        a->setChecked(_memory->Space() == QLatin1String(s.id));
        connect(a, &QAction::triggered, this, [this, id = QString::fromLatin1(s.id)] {
            QSettings().setValue(QStringLiteral("timeline/memory/space"), id);
            _memory->SetSpace(id);
        });
    }
    // The bands of the space drawn: over the CPU's 64 KB, or per page
    const bool pages = _memory->AnsweredSpace() == QLatin1String("ram");
    QMenu* bands = menu.addMenu(pages ? QStringLiteral("Bands per page") : QStringLiteral("Address bands"));
    for (int rows = pages ? kMinPageBands : kMinBands; rows <= (pages ? kMaxPageBands : kMaxBands); rows *= 2)
    {
        QAction* a = bands->addAction(QStringLiteral("%1 (%2 bytes each)").arg(rows).arg((pages ? 0x4000 : 0x10000) / rows));
        a->setCheckable(true);
        a->setChecked((pages ? _memory->PageRows() : _memory->Rows()) == rows);
        connect(a, &QAction::triggered, this, [this, rows, pages] {
            QSettings().setValue(pages ? QStringLiteral("timeline/memory/pageRows") : QStringLiteral("timeline/memory/rows"),
                                 rows);
            if (pages)
                _memory->SetPageRows(rows);
            else
                _memory->SetRows(rows);
        });
    }
    menu.addSeparator();
    for (int k = 0; k < MemoryGrid::kKinds; ++k)
    {
        QAction* a = menu.addAction(QStringLiteral("Show %1").arg(QLatin1String(kMemoryKindNames[k])));
        a->setCheckable(true);
        a->setChecked((_memoryKinds & (1u << k)) != 0);
        connect(a, &QAction::toggled, this, [this, k](bool on) {
            SetMemoryKinds(on ? _memoryKinds | (1u << k) : _memoryKinds & ~(1u << k));
        });
    }
}

void TimelineView::PaintBlocks(QPainter& p)
{
    if (!_expanded)
        return;
    const double top = BlocksTop();
    p.save();
    p.setClipping(false);
    p.setClipRect(QRectF(0, top, width(), height() - top));
    p.fillRect(QRectF(_header, top, width() - _header, height() - top), theme::kBg);
    if (_header > 0)
        p.fillRect(QRectF(0, top, _header, height() - top), theme::kPanel);
    for (int i = 0; i < kBlockCount; ++i)
    {
        const auto b = static_cast<Block>(i);
        const QRectF r = BlockRect(b);
        if (r.isEmpty() || r.bottom() < top || r.top() > height())
            continue;
        PaintBlockLayer(p, b, r);
    }
    if (_header > 0)
    {
        p.setPen(QPen(theme::kLine, 1));
        p.drawLine(QPointF(_header - 0.5, top), QPointF(_header - 0.5, height()));
    }
    p.restore();
}

void TimelineView::PaintBlockLayer(QPainter& p, Block block, const QRectF& r)
{
    // The layer is blitted pixel for pixel: the block's rectangle on whole device pixels, the painter only scaling
    // and moving (a rotated or sheared render, or a fractional place, draws straight)
    const QTransform& device = p.deviceTransform();
    const qreal dpr = p.device()->devicePixelRatioF();
    const QPointF at = device.map(r.topLeft());
    const QSize size(static_cast<int>(std::lround(width() * dpr)), static_cast<int>(std::lround(r.height() * dpr)));
    const auto whole = [](double v) { return std::abs(v - std::round(v)) < 1e-6; };
    if (device.type() > QTransform::TxScale || !qFuzzyCompare(device.m11(), dpr) || !qFuzzyCompare(device.m22(), dpr) ||
        !whole(at.x()) || !whole(at.y()) || !whole(r.height() * dpr) || size.isEmpty() || size.width() > 16384 ||
        size.height() > 16384)
    {
        PaintBlock(p, block, r);
        return;
    }
    const Position& pos = _session.GetPosition();
    BlockKey key;
    key.revision = _blocksRevision;
    key.width = width();
    key.dpr = dpr;
    key.height = r.height();
    key.header = _header;
    key.viewStart = _viewStart;
    key.framesPerPx = _framesPerPx;
    key.dark = theme::IsDark();
    key.folded = BlockFolded(block);
    key.first = pos.first;
    key.end = pos.end;
    key.history = pos.history;
    if (block == Block::Input)
        key.hover = _inputHover;
    if (block == Block::Watches && _watches != nullptr)
    {
        // The values the header shows at the playhead: a play moves the frame every paint, the values seldom change
        quint64 values = 1469598103934665603ull;
        for (int w = 0; w < _watches->List().size(); ++w)
        {
            qint64 value = 0;
            const bool known = _watches->ValueAt(w, pos.frame, value);
            values = (values ^ (known ? static_cast<quint64>(value) : 0x5A5A5A5A5A5A5A5Aull)) * 1099511628211ull;
        }
        key.values = values;
        key.drag = static_cast<int>(_drag);
        key.dragFrom = _dragWatch;
        key.dragTo = _dropWatch;
    }
    BlockLayer& layer = _blockLayers[static_cast<int>(block)];
    if (layer.image.isNull() || !(layer.key == key))
    {
        if (layer.image.size() != size)
            layer.image = QImage(size, QImage::Format_RGB32);
        layer.image.setDevicePixelRatio(dpr);
        QPainter lp(&layer.image);
        lp.setFont(p.font());  // what the widget's painter starts the block with
        lp.setPen(p.pen());
        lp.setBrush(p.brush());
        lp.setRenderHints(p.renderHints());
        lp.translate(0, -r.top());
        // What PaintBlocks fills under every block
        lp.fillRect(QRectF(_header, r.top(), width() - _header, r.height()), theme::kBg);
        if (_header > 0)
            lp.fillRect(QRectF(0, r.top(), _header, r.height()), theme::kPanel);
        PaintBlock(lp, block, r);
        layer.key = key;
    }
    p.drawImage(QPointF(0, r.top()), layer.image);
}

void TimelineView::PaintBlock(QPainter& p, Block block, const QRectF& r)
{
    PaintBlockTitle(p, block, QRectF(0, r.top(), width(), kBlockTitle));
    if (BlockFolded(block))
        return;
    const QRectF content(0, r.top() + kBlockTitle, width(), r.height() - kBlockTitle);
    switch (block)
    {
        case Block::Input:
            if (_inputRows.isEmpty())
                PaintBlockNote(p, content, QStringLiteral("no key or button held on this lineage"));
            else
                PaintInputs(p, content);
            break;
        case Block::Phases:
            PaintPhases(p, QRectF(0, r.top(), width(), kPhaseRow));
            break;
        case Block::Find:
            PaintFind(p, content);
            break;
        case Block::Watches:
            PaintWatches(p, content);
            break;
        case Block::Counters:
            PaintCounters(p, content);
            break;
        case Block::Memory:
            PaintMemory(p, content);
            break;
    }
}

void TimelineView::PaintBlockTitle(QPainter& p, Block block, const QRectF& row)
{
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, row.top() + 0.5), QPointF(width(), row.top() + 0.5));
    theme::DrawIcon(p, BlockFolded(block) ? QStringLiteral("chevron-right") : QStringLiteral("chevron-down"),
                    QRectF(3, row.top(), 14, row.height()), 12, theme::kText);
    QFont title = theme::Ui(10, QFont::DemiBold);
    title.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
    p.setFont(title);
    p.setPen(theme::kDim);
    const QString name = BlockName(block).toUpper();
    p.drawText(QRectF(18, row.top(), _header - 40, row.height()), Qt::AlignVCenter | Qt::AlignLeft, name);
    // What it holds, after the name
    QString count;
    if (block == Block::Input)
        count = _session.InputsCut() ? QStringLiteral("first %1 holds").arg(_session.InputSpans().size())
                                     : (_inputRows.isEmpty() ? QString() : QString::number(_inputRows.size()));
    else if (block == Block::Phases && _activity != nullptr)
        count = _activity->PhaseAnswer().phases.isEmpty() ? QString()
                                                           : QString::number(_activity->PhaseAnswer().phases.size());
    else if (block == Block::Counters)
        count = QString::number(Counters().size());
    else if (block == Block::Find && _finder != nullptr)
        count = QStringLiteral("%1 hits · %2 links").arg(_finder->Hits().size()).arg(_why != nullptr ? _why->Links().size() : 0);
    else if (block == Block::Watches && _watches != nullptr)
        count = !_watches->Error().isEmpty() ? _watches->Error()
                : _watches->Cut()            ? QStringLiteral("%1 · to F %2").arg(_watches->List().size()).arg(_watches->ReadTo())
                                             : QString::number(_watches->List().size());
    else if (block == Block::Memory && _memory != nullptr && _memory->Grid().Valid())
        count = _memory->Grid().space == QLatin1String("cpu") ? QStringLiteral("CPU 64K") : QStringLiteral("pages");
    if (!count.isEmpty())
    {
        const double nameWidth = p.fontMetrics().horizontalAdvance(name);
        p.setFont(theme::Mono(9.5));
        p.setPen(theme::kDim2);
        p.drawText(QRectF(18 + nameWidth + 6, row.top(), _header - 64 - nameWidth, row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, count);
    }
    theme::DrawIcon(p, QStringLiteral("more"), QRectF(_header - 22, row.top(), 16, row.height()), 12, theme::kDim2);
}

void TimelineView::PaintBlockNote(QPainter& p, const QRectF& content, const QString& text)
{
    p.setFont(theme::Ui(11));
    p.setPen(theme::kDim2);
    p.drawText(QRectF(_header + 10, content.top(), width() - _header - 20, kBlockEmpty), Qt::AlignVCenter | Qt::AlignLeft,
               text);
}

void TimelineView::PaintPhases(QPainter& p, const QRectF& content)
{
    const QVector<Facts>& phases = _activity->PhaseAnswer().phases;
    if (phases.isEmpty())
    {
        const QString waiting = _activity->Waiting();
        PaintBlockNote(p, content, waiting.isEmpty() ? QStringLiteral("reading…") : waiting);
        return;
    }
    p.save();
    p.setClipRect(QRectF(_header, content.top(), width() - _header, content.height()), Qt::IntersectClip);
    const QFont font = theme::Mono(9.5, QFont::Medium);
    const QFontMetricsF metrics(font);
    p.setFont(font);
    const double y = content.top() + 2;
    for (int i = 0; i < phases.size(); ++i)
    {
        const Facts& f = phases[i];
        const double x0 = std::max(_header - 2, XOf(static_cast<double>(f.from)));
        const double x1 = std::min(width() + 2.0, XOf(static_cast<double>(f.to + 1)));
        if (x1 < _header || x0 > width())
            continue;
        QColor color = PhaseColor(f.tags);
        color.setAlpha(theme::IsDark() ? 70 : 90);
        const QRectF bar(x0, y, std::max(1.0, x1 - x0 - 1), kPhaseRow - 2);
        p.fillRect(bar, color);
        const QString name = PhaseName(f.tags);
        if (bar.width() > metrics.horizontalAdvance(name) + 10)
        {
            p.setPen(theme::kText);
            p.drawText(bar.adjusted(5, 0, -2, 0), Qt::AlignVCenter | Qt::AlignLeft, name);
        }
    }
    p.restore();
}

int TimelineView::PhaseHit(const QPointF& at) const
{
    if (_activity == nullptr || at.x() < _header || !BlockDrawn(Block::Phases) || BlockFolded(Block::Phases))
        return -1;
    const QRectF r = BlockRect(Block::Phases);
    if (at.y() < r.top() || at.y() >= r.top() + kPhaseRow || at.y() < BlocksTop())
        return -1;
    const QVector<Facts>& phases = _activity->PhaseAnswer().phases;
    const double frame = FrameAt(at.x());
    for (int i = 0; i < phases.size(); ++i)
        if (frame >= static_cast<double>(phases[i].from) && frame < static_cast<double>(phases[i].to + 1))
            return i;
    return -1;
}

QString TimelineView::PhaseText(int phase) const
{
    if (_activity == nullptr || phase < 0 || phase >= _activity->PhaseAnswer().phases.size())
        return {};
    const Facts& f = _activity->PhaseAnswer().phases[phase];
    const double fps = _session.GetPosition().fps;
    QString text = QStringLiteral("<b>%1</b><br>F %2 – %3 (%4 frames, %5)")
                       .arg(PhaseName(f.tags).toHtmlEscaped())
                       .arg(f.from)
                       .arg(f.to)
                       .arg(f.to - f.from + 1)
                       .arg(theme::Time(f.to - f.from + 1, fps));
    if (f.tags.contains(QLatin1String("input")))
        text += QStringLiteral("<br>keys pressed");
    text += QStringLiteral("<br>OUT %1 · IN %2 · RAM changed %3 · screen frames %4")
                .arg(theme::Grouped(static_cast<qint64>(f.values.value("out"))))
                .arg(theme::Grouped(static_cast<qint64>(f.values.value("in"))))
                .arg(theme::Grouped(static_cast<qint64>(f.values.value("ram_pieces"))))
                .arg(theme::Grouped(static_cast<qint64>(f.values.value("screen_frames"))));
    return text;
}

void TimelineView::PaintCounters(QPainter& p, const QRectF& content)
{
    const TimelineAnswer& answer = _activity->BucketAnswer();
    const QStringList ids = Counters();
    if (ids.isEmpty())
    {
        const QString waiting = _activity->Waiting();
        PaintBlockNote(p, content, waiting.isEmpty() ? QStringLiteral("reading…") : waiting);
        return;
    }
    const QFont label = theme::Mono(10);
    const QFontMetricsF labelMetrics(label);
    const QString waiting = _activity->Waiting();
    const qreal dpr = p.device() != nullptr ? p.device()->devicePixelRatioF() : 1.0;
    std::vector<double> values;
    QImage bars;
    for (int r = 0; r < ids.size(); ++r)
    {
        const QString& id = ids[r];
        const double y = content.top() + r * kCounterRow;
        if (r % 2 == 1)
            p.fillRect(QRectF(_header, y, width() - _header, kCounterRow), theme::kGrid);
        p.setFont(label);
        p.setPen(theme::kText);
        p.drawText(QRectF(26, y, _header - 32, kCounterRow), Qt::AlignVCenter | Qt::AlignLeft,
                   labelMetrics.elidedText(CounterLabel(id, answer.devices), Qt::ElideRight,
                                           static_cast<int>(_header - 32)));
        const QRectF track(_header, y + 3, width() - _header, kCounterRow - 6);
        const QString missing = answer.buckets.isEmpty() ? (waiting.isEmpty() ? QStringLiteral("reading…") : waiting)
                                                         : CounterMissing(id, answer);
        if (!missing.isEmpty())
        {
            p.setFont(theme::Ui(10.5));
            p.setPen(theme::kDim2);
            p.drawText(track.adjusted(10, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, missing);
            continue;
        }
        // Per frame (a bucket's sum over its frames), scaled to the row's largest in view
        values.resize(answer.buckets.size());
        double peak = 0;
        for (int i = 0; i < answer.buckets.size(); ++i)
        {
            const Facts& f = answer.buckets[i];
            values[i] = f.values.value(id) / static_cast<double>(f.to - f.from + 1);
            const double x0 = XOf(static_cast<double>(f.from));
            const double x1 = XOf(static_cast<double>(f.to + 1));
            if (x1 >= _header && x0 <= width())
                peak = std::max(peak, values[i]);
        }
        if (peak <= 0)
            continue;
        // The bars written straight into the row's pixels (hundreds of fillRect calls took most of a repaint, R7a)
        const QSize size(static_cast<int>(std::ceil(track.width() * dpr)), static_cast<int>(std::ceil(track.height() * dpr)));
        if (bars.size() != size)
            bars = QImage(size, QImage::Format_ARGB32_Premultiplied);
        bars.fill(Qt::transparent);
        const QRgb pixel = theme::Alpha(kCounterColors[r % std::size(kCounterColors)], 210).rgba();
        const QRgb premultiplied = qPremultiply(pixel);
        for (int i = 0; i < answer.buckets.size(); ++i)
        {
            const double v = values[i];
            if (v <= 0)
                continue;
            const Facts& f = answer.buckets[i];
            const double x0 = std::max(_header, XOf(static_cast<double>(f.from)));
            const double x1 = std::min(static_cast<double>(width()), XOf(static_cast<double>(f.to + 1)));
            if (x1 <= x0)
                continue;
            // At least a pixel of height: a counter that moved shows; a gap of a pixel between wide bars
            const double h = std::max(1.0, track.height() * v / peak);
            const double w = std::max(1.0, x1 - x0 - (x1 - x0 > 3 ? 1 : 0));
            const int c0 = std::clamp(static_cast<int>(std::lround((x0 - _header) * dpr)), 0, size.width() - 1);
            const int c1 = std::clamp(static_cast<int>(std::lround((x0 + w - _header) * dpr)), c0 + 1, size.width());
            const int rows = std::clamp(static_cast<int>(std::lround(h * dpr)), 1, size.height());
            for (int y = size.height() - rows; y < size.height(); ++y)
                std::fill_n(reinterpret_cast<QRgb*>(bars.scanLine(y)) + c0, c1 - c0, premultiplied);
        }
        bars.setDevicePixelRatio(dpr);
        p.drawImage(track.topLeft(), bars);
    }
}

QPair<int, int> TimelineView::CounterHit(const QPointF& at) const
{
    if (_activity == nullptr || at.x() < _header || !BlockDrawn(Block::Counters) || BlockFolded(Block::Counters))
        return {-1, -1};
    const QRectF r = BlockRect(Block::Counters);
    const double rowY = at.y() - r.top() - kBlockTitle;
    if (rowY < 0 || at.y() >= r.bottom() || at.y() < BlocksTop())
        return {-1, -1};
    const int row = static_cast<int>(rowY / kCounterRow);
    if (row >= Counters().size())
        return {-1, -1};
    const QVector<Facts>& buckets = _activity->BucketAnswer().buckets;
    const double frame = FrameAt(at.x());
    for (int i = 0; i < buckets.size(); ++i)
        if (frame >= static_cast<double>(buckets[i].from) && frame < static_cast<double>(buckets[i].to + 1))
            return {row, i};
    return {-1, -1};
}

void TimelineView::PaintMemory(QPainter& p, const QRectF& content)
{
    const MemoryGrid& grid = _memory->Grid();
    if (!grid.Valid())
    {
        const QString waiting = _memory->Waiting();
        const QString error = _memory->LastError();
        PaintBlockNote(p, content,
                       !error.isEmpty() ? error : (waiting.isEmpty() ? QStringLiteral("reading…") : waiting));
        return;
    }
    if (!grid.covered)
    {
        PaintBlockNote(p, content, QStringLiteral("the coverage index holds none of these frames"));
        return;
    }
    const double rowH = MemoryRowHeight();
    const int rows = static_cast<int>(grid.rows.size());
    // The grid as pixels, a cell each: a kind's color over the background, stronger for more addresses of the band
    // (the square root of its share of the kind's largest cell: a single byte shows)
    const bool dark = theme::IsDark();
    if (_memoryImageAnswers != _memory->Answers() || _memoryImageKinds != _memoryKinds || _memoryImageDark != dark ||
        _memoryImage.width() != grid.columns || _memoryImage.height() != rows)
    {
        _memoryImageAnswers = _memory->Answers();
        _memoryImageKinds = _memoryKinds;
        _memoryImageDark = dark;
        _memoryImage = QImage(grid.columns, rows, QImage::Format_RGB32);
        const QColor bg = theme::kBg;
        QColor colors[MemoryGrid::kKinds];
        for (int k = 0; k < MemoryGrid::kKinds; ++k)
            colors[k] = MemoryKindColor(k);
        // Read under written under executed: the rarer kinds on top
        static const int kOrder[] = {MemoryGrid::kRead, MemoryGrid::kWritten, MemoryGrid::kExecuted};
        for (int r = 0; r < rows; ++r)
        {
            auto* line = reinterpret_cast<QRgb*>(_memoryImage.scanLine(r));
            for (int c = 0; c < grid.columns; ++c)
            {
                double red = bg.redF(), green = bg.greenF(), blue = bg.blueF();
                for (const int k : kOrder)
                {
                    if ((_memoryKinds & (1u << k)) == 0 || grid.max[k] == 0)
                        continue;
                    const quint32 n = grid.Cell(k, r, c);
                    if (n == 0)
                        continue;
                    const double a = 0.3 + 0.7 * std::sqrt(static_cast<double>(n) / grid.max[k]);
                    red += (colors[k].redF() - red) * a;
                    green += (colors[k].greenF() - green) * a;
                    blue += (colors[k].blueF() - blue) * a;
                }
                line[c] = qRgb(static_cast<int>(red * 255), static_cast<int>(green * 255), static_cast<int>(blue * 255));
            }
        }
    }
    const Position& pos = _session.GetPosition();
    const double lastX = XOf(static_cast<double>(std::max(pos.first, pos.end - 1) + 1));
    const double x0 = XOf(static_cast<double>(grid.from));
    const double x1 = XOf(static_cast<double>(grid.from + grid.columns * grid.bucket));
    const QRectF target(x0, content.top() + 2, x1 - x0, rows * rowH);
    p.save();
    p.setClipRect(QRectF(_header, content.top(), std::max(0.0, std::min<double>(width(), lastX) - _header),
                         content.height()),
                  Qt::IntersectClip);
    // Scaled to the target's device pixels once per grid and zoom (a scaling draw on every paint was a tenth of a
    // repaint, R7a), then a plain copy at a whole device pixel
    const qreal dpr = p.device() != nullptr ? p.device()->devicePixelRatioF() : 1.0;
    const QSize device(std::max(1, static_cast<int>(std::lround(target.width() * dpr))),
                       std::max(1, static_cast<int>(std::lround(target.height() * dpr))));
    if (device.width() <= 16384)
    {
        if (_memoryScaledSource != _memoryImage.cacheKey() || _memoryScaled.size() != device ||
            _memoryScaled.devicePixelRatio() != dpr)
        {
            _memoryScaledSource = _memoryImage.cacheKey();
            _memoryScaled = _memoryImage.scaled(device, Qt::IgnoreAspectRatio, Qt::FastTransformation);
            _memoryScaled.setDevicePixelRatio(dpr);
        }
        p.drawImage(QPointF(std::round(target.left() * dpr) / dpr, std::round(target.top() * dpr) / dpr), _memoryScaled);
    }
    else
    {
        // Zoomed in far: the grid's few columns span a huge width; scaled on the fly, clipped to the view
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(target, _memoryImage);
    }
    p.restore();

    // The header: the address at each window (cpu) or the page at its first band (ram), a line between them
    const QFont font = theme::Mono(9);
    const QFontMetricsF metrics(font);
    p.setFont(font);
    double lastLabel = -1e9;
    for (int r = 0; r < rows; ++r)
    {
        const MemoryGrid::Row& row = grid.rows[r];
        const bool boundary = grid.space == QLatin1String("cpu") ? row.from % 0x4000 == 0
                                                                 : (r == 0 || grid.rows[r - 1].page != row.page);
        if (!boundary)
            continue;
        const double y = content.top() + 2 + r * rowH;
        if (r > 0)
        {
            p.setPen(QPen(theme::Alpha(theme::kLine2, 160), 1));
            p.drawLine(QPointF(_header, y + 0.5), QPointF(std::min<double>(width(), lastX), y + 0.5));
        }
        if (y - lastLabel < metrics.height())
            continue;  // too close to the label above
        lastLabel = y;
        const QString text = grid.space == QLatin1String("cpu")
                                 ? QStringLiteral("#%1").arg(row.from, 4, 16, QLatin1Char('0')).toUpper()
                                 : (row.page == MemoryGrid::kRomPage ? QStringLiteral("ROM")
                                                                     : QStringLiteral("RAM %1").arg(row.page));
        p.setPen(theme::kDim);
        p.drawText(QRectF(26, y, _header - 32, metrics.height()), Qt::AlignTop | Qt::AlignLeft, text);
    }
    // The kinds drawn, as a legend under the labels when there is room
    const double legendY = content.top() + 2 + rows * rowH - metrics.height();
    if (legendY - lastLabel >= metrics.height() * 2)
    {
        double x = 26;
        for (int k = 0; k < MemoryGrid::kKinds; ++k)
        {
            if ((_memoryKinds & (1u << k)) == 0)
                continue;
            p.fillRect(QRectF(x, legendY + 3, 7, 7), MemoryKindColor(k));
            static const char* const kShort[MemoryGrid::kKinds] = {"exec", "write", "read"};
            const QString name = QLatin1String(kShort[k]);
            p.setPen(theme::kDim2);
            p.drawText(QRectF(x + 10, legendY, 60, metrics.height()), Qt::AlignTop | Qt::AlignLeft, name);
            x += 12 + metrics.horizontalAdvance(name) + 8;
        }
    }
}

QPair<int, int> TimelineView::MemoryHit(const QPointF& at) const
{
    if (_memory == nullptr || at.x() < _header || !BlockDrawn(Block::Memory) || BlockFolded(Block::Memory))
        return {-1, -1};
    const MemoryGrid& grid = _memory->Grid();
    if (!grid.Valid() || grid.rows.isEmpty() || at.y() < BlocksTop())
        return {-1, -1};
    const QRectF r = BlockRect(Block::Memory);
    const double rowY = at.y() - r.top() - kBlockTitle - 2;
    if (rowY < 0)
        return {-1, -1};
    const int row = static_cast<int>(rowY / MemoryRowHeight());
    const double frame = FrameAt(at.x());
    const auto column = static_cast<qint64>(std::floor((frame - static_cast<double>(grid.from)) / grid.bucket));
    if (row >= grid.rows.size() || column < 0 || column >= grid.columns)
        return {-1, -1};
    return {row, static_cast<int>(column)};
}

/// endregion </Blocks>

/// region <Input>

void TimelineView::wheelEvent(QWheelEvent* event)
{
    if (!_session.GetPosition().valid)
        return;
    const QPoint angle = event->angleDelta();
    const QPoint pixels = event->pixelDelta();
    const double x = std::max<double>(_header, event->position().x());
    // Ctrl+wheel over the Memory block: more or fewer address bands (a notch doubles or halves them)
    if ((event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) && _memory != nullptr &&
        BlockDrawn(Block::Memory) && !BlockFolded(Block::Memory) && event->position().y() >= BlocksTop() &&
        BlockRect(Block::Memory).contains(event->position()))
    {
        _bandWheel += angle.y() != 0 ? angle.y() : (pixels.isNull() ? 0 : pixels.y() * 4);
        const int steps = _bandWheel / 120;
        _bandWheel -= steps * 120;
        if (steps != 0)
            StepMemoryBands(steps);
        event->accept();
        return;
    }
    // Over the blocks' column: the blocks scroll up and down
    if (event->position().y() >= BlocksTop() && event->position().x() < _header && MaxBlocksScroll() > 0)
    {
        const double dy = pixels.isNull() ? angle.y() / 120.0 * kInputRow * 3 : pixels.y();
        ScrollBlocksTo(_blocksScroll - dy);
        event->accept();
        return;
    }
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
        if (const int barrier = BarrierHit(help->pos()); barrier >= 0)
        {
            QToolTip::showText(help->globalPos(), BarrierText(barrier), this);
            return true;
        }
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
        if (const int phase = PhaseHit(help->pos()); phase >= 0)
        {
            QToolTip::showText(help->globalPos(), PhaseText(phase), this);
            return true;
        }
        if (const auto [row, index] = FindHit(help->pos()); row >= 0)
        {
            QToolTip::showText(help->globalPos(), FindText(row, index), this);
            return true;
        }
        if (const auto [watch, change] = WatchHit(help->pos()); watch >= 0)
        {
            const QString text = WatchText(watch, change, FrameAt(help->pos().x()));
            if (text.isEmpty())
                QToolTip::hideText();
            else
                QToolTip::showText(help->globalPos(), text, this);
            return true;
        }
        if (const auto [row, bucket] = CounterHit(help->pos()); row >= 0 && _activity != nullptr)
        {
            const TimelineAnswer& answer = _activity->BucketAnswer();
            const Facts& f = answer.buckets[bucket];
            const QString id = Counters()[row];
            const double value = f.values.value(id);
            const qint64 frames = f.to - f.from + 1;
            QString text = QStringLiteral("<b>%1</b>: %2").arg(CounterLabel(id, answer.devices, true).toHtmlEscaped(),
                                                               theme::Grouped(static_cast<qint64>(value)));
            text += frames > 1 ? QStringLiteral("<br>F %1 – %2 (%3 frames, %4 a frame)")
                                     .arg(f.from)
                                     .arg(f.to)
                                     .arg(frames)
                                     .arg(value / static_cast<double>(frames), 0, 'f', 1)
                               : QStringLiteral("<br>F %1").arg(f.from);
            QToolTip::showText(help->globalPos(), text, this);
            return true;
        }
        if (const auto [row, column] = MemoryHit(help->pos()); row >= 0)
        {
            const MemoryGrid& grid = _memory->Grid();
            const MemoryGrid::Row& band = grid.rows[row];
            const qint64 from = grid.from + column * grid.bucket;
            const qint64 to = std::min(from + grid.bucket - 1, grid.to);
            QString text = QStringLiteral("<b>%1</b>").arg(band.label.toHtmlEscaped());
            text += from == to ? QStringLiteral("<br>F %1").arg(from) : QStringLiteral("<br>F %1 – %2").arg(from).arg(to);
            for (int k = 0; k < MemoryGrid::kKinds; ++k)
                if (!grid.cells[k].isEmpty())
                    text += QStringLiteral("<br>%1: %2 byte(s)")
                                .arg(QLatin1String(kMemoryKindNames[k]))
                                .arg(grid.Cell(k, row, column));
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
    if (_header > 0 && TracksButton().contains(at))
    {
        TracksMenu(mapToGlobal(TracksButton().bottomLeft().toPoint()));
        return;
    }
    if (Disclosure().contains(at) || (_header > 0 && _thumbnails != nullptr && BlocksButton().contains(at)))
    {
        SetExpanded(!_expanded);
        return;
    }
    if (const int block = BlockTitleAt(at); block >= 0)
    {
        // The title folds the block; its ⋯ (the title's right end) opens its menu
        const auto b = static_cast<Block>(block);
        if (at.x() < _header && at.x() >= _header - 24)
            BlockMenu(event->globalPosition().toPoint(), b);
        else
            SetBlockFolded(b, !BlockFolded(b));
        return;
    }
    // A watch's name: a drag moves it to another row (a double click edits it)
    if (at.x() < _header && BlockTitleAt(at) < 0)
        if (const int watch = WatchHit(at).first; watch >= 0)
        {
            _drag = Drag::Watch;
            _dragWatch = _dropWatch = watch;
            _pressAt = at;
            return;
        }
    if (at.y() >= BlocksTop() && at.x() < _header)
        return;  // the blocks' row names (a watch's name: a double click edits it, the right button its menu)
    // A watch's change: the playhead lands on the write
    if (const auto [watch, change] = WatchHit(at); watch >= 0 && change >= 1)
    {
        GoToWrite(watch, change);
        return;
    }
    // A hit or a link: the playhead goes to its moment
    if (const auto [row, index] = FindHit(at); row >= 0)
    {
        if (row == 0)
            _finder->Select(index);
        else
            _why->Select(index);
        return;
    }
    // A barrier on the ruler: the playhead goes to its moment
    if (const int barrier = BarrierHit(at); barrier >= 0)
    {
        const Barrier& b = _session.Barriers()[barrier];
        _session.SeekExact(b.frame, b.tinframe);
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
    if (_drag == Drag::Watch)
    {
        if (std::abs(at.y() - _pressAt.y()) < 4 && _dropWatch == _dragWatch)
            return;  // not a drag yet
        setCursor(Qt::ClosedHandCursor);
        const QRectF r = BlockRect(Block::Watches);
        const int count = _watches != nullptr ? static_cast<int>(_watches->List().size()) : 0;
        const int target = std::clamp(static_cast<int>(std::floor((at.y() - r.top() - kBlockTitle - 2) / kWatchRow)), 0,
                                      std::max(0, count - 1));
        if (target != _dropWatch)
        {
            _dropWatch = target;
            update();
        }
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
            QToolTip::showText(event->globalPosition().toPoint(), InputTextAt(at), this);
        else
            QToolTip::hideText();
        update();
    }
    HoverAt(at);
}

void TimelineView::mouseReleaseEvent(QMouseEvent* event)
{
    if (_drag == Drag::Watch)
    {
        unsetCursor();
        const int from = _dragWatch;
        const int to = _dropWatch;
        _drag = Drag::None;
        _dragWatch = _dropWatch = -1;
        if (_watches != nullptr && from >= 0 && from < _watches->List().size() && to != from)
            _watches->Move(_watches->List()[from].name, to);
        update();
        return;
    }
    const bool click = _drag == Drag::Pan && !_panMoved && event->button() == Qt::RightButton;
    if (_drag == Drag::Pan)
        unsetCursor();
    if (_drag == Drag::Scroll)
        update();
    _drag = Drag::None;
    // A right click without a drag on the ruler: what its labels show; on the lanes: the marks; on a block's title or
    // in the blocks' column: the block's menu
    int blockAt = -1;
    if (click && _pressAt.y() >= BlocksTop())
        for (int i = 0; i < kBlockCount; ++i)
            if (BlockRect(static_cast<Block>(i)).contains(_pressAt) &&
                (_pressAt.x() < _header || BlockTitleAt(_pressAt) == i))
                blockAt = i;
    const int watchAt = click && _pressAt.x() < _header && BlockTitleAt(_pressAt) < 0 ? WatchHit(_pressAt).first : -1;
    if (watchAt >= 0)
        WatchMenu(event->globalPosition().toPoint(), watchAt);
    else if (blockAt >= 0)
        BlockMenu(event->globalPosition().toPoint(), static_cast<Block>(blockAt));
    else if (click && _pressAt.y() >= BlocksTop())
    {
        // the blocks' tracks: a hold's menu on the input track, the memory grid's cell menu; the others have none yet
        if (InputHit(_pressAt) >= 0)
            InputHoldMenu(event->globalPosition().toPoint(), _pressAt);
        else if (const int row = MemoryHit(_pressAt).first; row >= 0)
            MemoryCellMenu(event->globalPosition().toPoint(), row);
    }
    else if (click && _pressAt.x() < _header && _pressAt.y() >= kLanesTop && LaneAt(_pressAt.y()) >= 0)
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

QColor TimelineView::BarrierColor(const QString& kind)
{
    // Fixed hues by kind (README §3: the marker hues): the tape amber, a disk blue, a debugger's edit red, a reset
    // violet, anything else gray
    if (kind == QLatin1String("tape_control"))
        return theme::TagColor(10);
    if (kind == QLatin1String("disk_write"))
        return theme::TagColor(13);
    if (kind == QLatin1String("debugger_edit"))
        return theme::TagColor(8);
    if (kind == QLatin1String("hardware_reset"))
        return theme::TagColor(14);
    return theme::kDim;
}

int TimelineView::BarrierHit(const QPointF& at) const
{
    if (at.x() < _header || at.y() < kRuler - 2 * kBarrierSize - 4 || at.y() >= kRuler)
        return -1;
    const QVector<Barrier>& barriers = _session.Barriers();
    int best = -1;
    double bestDx = kBarrierSize + 2.0;
    for (int i = 0; i < barriers.size(); ++i)
    {
        const double dx = std::abs(at.x() - XOf(static_cast<double>(barriers[i].frame)));
        if (dx < bestDx)
        {
            bestDx = dx;
            best = i;
        }
    }
    return best;
}

QString TimelineView::BarrierText(int barrier) const
{
    const QVector<Barrier>& barriers = _session.Barriers();
    if (barrier < 0 || barrier >= barriers.size())
        return {};
    const Barrier& b = barriers[barrier];
    QString text = QStringLiteral("<b>Barrier: %1</b>").arg(BarrierKindName(b.kind).toHtmlEscaped());
    if (!b.reason.isEmpty())
        text += QStringLiteral("<br>%1").arg(b.reason.toHtmlEscaped());
    text += QStringLiteral("<br>%1 · F %2 T %3")
                .arg(theme::Time(b.frame, _session.GetPosition().fps))
                .arg(b.frame)
                .arg(b.tinframe);
    text += QStringLiteral("<br><i>A replay stops here: the machine changed outside the recorded input</i>");
    return text;
}

void TimelineView::PaintBarriers(QPainter& p)
{
    const QVector<Barrier>& barriers = _session.Barriers();
    if (barriers.isEmpty())
        return;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    const double cy = kRuler - kBarrierSize - 2;
    double lastX = -1e9;
    for (const Barrier& b : barriers)
    {
        const double x = std::round(XOf(static_cast<double>(b.frame))) + 0.5;
        if (x < _header - kBarrierSize || x > width() + kBarrierSize)
            continue;
        const QColor color = BarrierColor(b.kind);
        // A faint guide down the lanes: where a replay of the active lineage stops
        if (x - lastX >= 2)
        {
            p.setPen(QPen(theme::Alpha(color, 90), 1, Qt::DashLine));
            p.drawLine(QPointF(x, kRuler), QPointF(x, LanesBottom()));
        }
        lastX = x;
        const QPointF diamond[4] = {{x, cy - kBarrierSize}, {x + kBarrierSize, cy}, {x, cy + kBarrierSize},
                                    {x - kBarrierSize, cy}};
        p.setPen(QPen(theme::kPanel2, 1));
        p.setBrush(color);
        p.drawPolygon(diamond, 4);
    }
    p.restore();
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
    menu.addAction(QStringLiteral("New branch at the playhead…"), QKeySequence(Qt::Key_B), this,
                   [this] { NewBranchHere(); });
    menu.exec(global);
}

void TimelineView::NewBranchHere()
{
    const Position& pos = _session.GetPosition();
    if (!pos.valid || !pos.history)
        return;
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, QStringLiteral("New branch"),
                              QStringLiteral("A new branch at F %1 (empty: the emulator names it)").arg(pos.frame),
                              QLineEdit::Normal, QString(), &ok);
    if (ok)
        _session.CreateBranchHere(name);
}

void TimelineView::PruneBranches()
{
    if (!_session.GetPosition().history)
        return;
    PruneDialog form(_session.Branches(), this);
    if (form.exec() != QDialog::Accepted)
        return;
    const QJsonObject filter = form.Filter();
    QPointer<TimelineView> self(this);
    _session.PruneBranches(filter, true, [self, filter](bool ok, const QJsonObject& answer) {
        if (!self || !ok)
            return;
        const int count = static_cast<int>(answer.value("would_delete").toArray().size());
        if (count == 0)
        {
            QMessageBox::information(self, QStringLiteral("Prune branches"),
                                     QStringLiteral("Nothing to delete: %1").arg(answer.value("text").toString()));
            return;
        }
        QMessageBox box(QMessageBox::Warning, QStringLiteral("Prune branches"),
                        QStringLiteral("Delete %1 branch%2 with %3 frames?\n\n%4")
                            .arg(count)
                            .arg(count == 1 ? "" : "es")
                            .arg(answer.value("frames").toInteger())
                            .arg(PruneNames(answer, 12)),
                        QMessageBox::Cancel, self);
        QPushButton* go = box.addButton(QStringLiteral("Delete"), QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() == go && self)
            self->_session.PruneBranches(filter, false, {});
    });
}

void TimelineView::SaveHistoryAs(bool lineage)
{
    if (!_session.GetPosition().history)
        return;
    QSettings settings;
    const QString folder = settings.value(QStringLiteral("timeline/saveFolder")).toString();
    const QString path = QFileDialog::getSaveFileName(
        this, lineage ? QStringLiteral("Save this lineage (written by the emulator)")
                      : QStringLiteral("Save all branches (written by the emulator)"),
        folder.isEmpty() ? QStringLiteral("history.ttd") : folder + QStringLiteral("/history.ttd"),
        QStringLiteral("TTD sessions (*.ttd)"));
    if (path.isEmpty())
        return;
    settings.setValue(QStringLiteral("timeline/saveFolder"), QFileInfo(path).absolutePath());
    QPointer<TimelineView> self(this);
    _session.SaveHistory(path, lineage, [self, path](bool ok, const QString& text) {
        if (!self)
            return;
        if (ok)
            QToolTip::showText(QCursor::pos(),
                               QStringLiteral("Saved %1 (%2 bytes)").arg(QFileInfo(path).fileName(), text), self);
        else
            QMessageBox::warning(self, QStringLiteral("Save"), QStringLiteral("Not saved: %1").arg(text));
    });
}

bool TimelineView::GoToBarrier(bool forward)
{
    const Position& pos = _session.GetPosition();
    const QVector<Barrier>& barriers = _session.Barriers();
    const int i = NextBarrier(barriers, pos.frame, pos.tinframe, forward);
    if (i < 0)
        return false;
    _session.SeekExact(barriers[i].frame, barriers[i].tinframe);
    return true;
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
    menu.addAction(QStringLiteral("Switch back"), QKeySequence(Qt::SHIFT | Qt::Key_B), this,
                   [this] { _session.SwitchBack(); });
    if (b.active)
        menu.addAction(QStringLiteral("New branch at the playhead…"), QKeySequence(Qt::Key_B), this,
                       [this] { NewBranchHere(); });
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
    if (b.active)
        menu.addAction(QStringLiteral("Save this lineage as…"), this, [this] { SaveHistoryAs(true); });
    menu.addAction(QStringLiteral("Save all branches as…"), this, [this] { SaveHistoryAs(false); });
    menu.addAction(QStringLiteral("Prune branches…"), this, [this] { PruneBranches(); });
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
    if (event->button() != Qt::LeftButton)
        return;
    if (event->position().y() < kRuler)
        FitAll();
    else if (event->position().x() < _header && BlockTitleAt(event->position()) < 0)
        if (const int watch = WatchHit(event->position()).first; watch >= 0)
        {
            _drag = Drag::None;  // the second press began a drag: the form takes the release
            _dragWatch = _dropWatch = -1;
            EditWatch(watch);
        }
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

namespace studio
{

TimelineScrollBar::TimelineScrollBar(TimelineView& timeline, QWidget* parent) : QWidget(parent), _timeline(timeline)
{
    setFixedHeight(kHeight);
    setVisible(false);
    // Every repaint of the timeline may have moved its view (a zoom, a pan, a page, the history growing)
    _timeline.installEventFilter(this);
}

QSize TimelineScrollBar::sizeHint() const
{
    return {100, kHeight};
}

bool TimelineScrollBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == &_timeline && (event->type() == QEvent::Paint || event->type() == QEvent::Resize))
    {
        update();
        // Showing or hiding changes the layout: not from inside the timeline's paint
        QTimer::singleShot(0, this, &TimelineScrollBar::Sync);
    }
    return QWidget::eventFilter(watched, event);
}

void TimelineScrollBar::Sync()
{
    const bool needed = _timeline.GetHorizontalScroll().Needed();
    if (needed != isVisible() && !_dragging)
        setVisible(needed);
}

QRectF TimelineScrollBar::Track() const
{
    const double left = _timeline.GetHorizontalScroll().header + 2;
    return QRectF(left, 3, std::max(1.0, width() - left - 2), kHeight - 6);
}

QRectF TimelineScrollBar::Thumb() const
{
    const TimelineView::HorizontalScroll s = _timeline.GetHorizontalScroll();
    if (!s.Needed())
        return {};
    const QRectF track = Track();
    const double range = s.hi - s.lo;
    const double w = std::clamp(track.width() * s.visible / (range + s.visible), 24.0, track.width());
    const double x = track.left() + (range > 0 ? (track.width() - w) * (s.start - s.lo) / range : 0);
    return QRectF(x, track.top(), w, track.height());
}

void TimelineScrollBar::MoveThumbTo(double thumbLeft)
{
    const TimelineView::HorizontalScroll s = _timeline.GetHorizontalScroll();
    const QRectF track = Track();
    const double room = std::max(1.0, track.width() - Thumb().width());
    _timeline.ScrollToFrame(s.lo + (s.hi - s.lo) * (thumbLeft - track.left()) / room);
}

void TimelineScrollBar::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kBg);
    const QRectF thumb = Thumb();
    if (thumb.isEmpty())
        return;
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(theme::Alpha(theme::kLine2, 90));
    p.drawRoundedRect(Track(), 3, 3);
    p.setBrush(_dragging ? theme::kDim : theme::kLine2);
    p.drawRoundedRect(thumb, 3, 3);
}

void TimelineScrollBar::mousePressEvent(QMouseEvent* event)
{
    const QRectF thumb = Thumb();
    if (thumb.isEmpty() || event->button() != Qt::LeftButton)
        return;
    const double x = event->position().x();
    // A press on the track jumps the thumb's middle there, then drags it
    if (!thumb.contains(QPointF(x, thumb.center().y())))
        MoveThumbTo(x - thumb.width() / 2);
    _grab = x - Thumb().left();
    _dragging = true;
    update();
}

void TimelineScrollBar::mouseMoveEvent(QMouseEvent* event)
{
    if (_dragging)
        MoveThumbTo(event->position().x() - _grab);
}

void TimelineScrollBar::mouseReleaseEvent(QMouseEvent*)
{
    _dragging = false;
    update();
    Sync();
}

void TimelineScrollBar::wheelEvent(QWheelEvent* event)
{
    // Either wheel axis pans: a plain mouse wheel over the bar scrolls the history sideways
    const TimelineView::HorizontalScroll s = _timeline.GetHorizontalScroll();
    const QPoint pixels = event->pixelDelta();
    const QPoint angle = event->angleDelta();
    const double d = !pixels.isNull() ? (std::abs(pixels.x()) > std::abs(pixels.y()) ? pixels.x() : pixels.y())
                                      : (std::abs(angle.x()) > std::abs(angle.y()) ? angle.x() : angle.y()) / 2.0;
    const double perPx = s.visible / std::max(1.0, width() - s.header);
    _timeline.ScrollToFrame(s.start - d * perPx);
    event->accept();
}

/// region <Find block>

void TimelineView::SetFind(Finder* finder, CauseChain* why)
{
    _finder = finder;
    _why = why;
    const auto refresh = [this] {
        updateGeometry();
        ScrollBlocksTo(_blocksScroll);
        BlocksChanged();
        NoteBlocksHeight();
    };
    if (_finder != nullptr)
        connect(_finder, &Finder::changed, this, refresh);
    if (_why != nullptr)
        connect(_why, &CauseChain::changed, this, refresh);
}

bool TimelineView::WhyDot(int link, QPointF& at, const QRectF& content) const
{
    const WhyLink& l = _why->Links()[link];
    if (!l.hasMoment)
        return false;
    at = QPointF(XOf(static_cast<double>(l.frame) + 0.5), content.top() + kFindRow + kFindRow / 2.0 + 2);
    return true;
}

void TimelineView::PaintFind(QPainter& p, const QRectF& content)
{
    const QRectF found(0, content.top() + 2, width(), kFindRow);
    const QRectF why(0, content.top() + 2 + kFindRow, width(), kFindRow);
    // The rows' names in the header column
    p.setFont(theme::Ui(10.5));
    p.setPen(theme::kDim);
    p.drawText(QRectF(18, found.top(), _header - 24, found.height()), Qt::AlignVCenter | Qt::AlignLeft,
               QStringLiteral("Found"));
    p.drawText(QRectF(18, why.top(), _header - 24, why.height()), Qt::AlignVCenter | Qt::AlignLeft,
               QStringLiteral("Why"));
    p.save();
    p.setClipRect(QRectF(_header, content.top(), width() - _header, content.height()), Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Hits: a tick each, the selected one brighter and taller
    const QColor hue(0xf0, 0xa8, 0x44);
    const QVector<FoundHit>& hits = _finder->Hits();
    if (hits.isEmpty())
    {
        const QString status = _finder->HasQuery() ? _finder->Status() : QString();
        p.setFont(theme::Ui(10.5));
        p.setPen(theme::kDim2);
        p.drawText(found.adjusted(_header + 10, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft,
                   status.isEmpty() ? QStringLiteral("no search") : status);
    }
    for (int i = 0; i < hits.size(); ++i)
    {
        const double x = XOf(static_cast<double>(hits[i].frame) + 0.5);
        if (x < _header - 2 || x > width() + 2)
            continue;
        const bool selected = i == _finder->Selected();
        QColor c = hue;
        c.setAlpha(selected ? 255 : 150);
        p.setPen(QPen(c, selected ? 3 : 1.5));
        p.drawLine(QPointF(x, found.top() + (selected ? 1 : 4)), QPointF(x, found.bottom() - (selected ? 1 : 4)));
    }

    // Links: a dot at each moment, joined to the link it explains (its parent, later, to the right)
    if (_why != nullptr && _why->HasChain())
    {
        const QVector<WhyLink>& links = _why->Links();
        const QColor link(0x5f, 0xb8, 0xe8);
        p.setPen(QPen(theme::Alpha(link, 120), 1));
        for (int i = 0; i < links.size(); ++i)
        {
            QPointF a;
            QPointF b;
            if (links[i].parent >= 0 && WhyDot(i, a, content) && WhyDot(links[i].parent, b, content))
                p.drawLine(a, b);
        }
        for (int i = 0; i < links.size(); ++i)
        {
            QPointF a;
            if (!WhyDot(i, a, content))
                continue;
            const bool selected = i == _why->Selected();
            p.setPen(selected ? QPen(theme::kText, 1.5) : Qt::NoPen);
            p.setBrush(links[i].stop.isEmpty() ? link : theme::Alpha(link, 140));
            p.drawEllipse(a, selected ? 4.5 : 3.5, selected ? 4.5 : 3.5);
        }
        if (links.isEmpty())
        {
            p.setFont(theme::Ui(10.5));
            p.setPen(theme::kDim2);
            p.drawText(why.adjusted(_header + 10, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft, _why->Status());
        }
    }
    p.restore();
}

QPair<int, int> TimelineView::FindHit(const QPointF& at) const
{
    if (_finder == nullptr || at.x() < _header || !BlockDrawn(Block::Find) || BlockFolded(Block::Find))
        return {-1, -1};
    const QRectF r = BlockRect(Block::Find);
    const QRectF content(0, r.top() + kBlockTitle, width(), r.height() - kBlockTitle);
    const double y = at.y() - content.top() - 2;
    if (y < 0 || y >= 2 * kFindRow)
        return {-1, -1};
    constexpr double kReach = 5;  // px either side of a tick or a dot
    int best = -1;
    double bestDistance = kReach;
    if (y < kFindRow)
    {
        const QVector<FoundHit>& hits = _finder->Hits();
        for (int i = 0; i < hits.size(); ++i)
        {
            const double d = std::abs(XOf(static_cast<double>(hits[i].frame) + 0.5) - at.x());
            if (d <= bestDistance)
            {
                best = i;
                bestDistance = d;
            }
        }
        return best >= 0 ? QPair<int, int>{0, best} : QPair<int, int>{-1, -1};
    }
    if (_why == nullptr)
        return {-1, -1};
    for (int i = 0; i < _why->Links().size(); ++i)
    {
        QPointF dot;
        if (!WhyDot(i, dot, content))
            continue;
        const double d = std::abs(dot.x() - at.x());
        if (d <= bestDistance)
        {
            best = i;
            bestDistance = d;
        }
    }
    return best >= 0 ? QPair<int, int>{1, best} : QPair<int, int>{-1, -1};
}

QString TimelineView::FindText(int row, int index) const
{
    if (row == 0)
    {
        const FoundHit& h = _finder->Hits()[index];
        QString text = QStringLiteral("<b>%1:%2</b>").arg(h.frame).arg(h.tinframe);
        if (h.pc >= 0)
            text += QStringLiteral(" · #%1 %2").arg(h.pc, 4, 16, QLatin1Char('0')).arg(h.text.toHtmlEscaped());
        if (h.before >= 0)
            text += QStringLiteral("<br>%1 → %2").arg(h.before).arg(h.after);
        if (!h.why.isEmpty())
            text += QStringLiteral("<br>%1").arg(h.why.toHtmlEscaped());
        return text;
    }
    const WhyLink& l = _why->Links()[index];
    QString text = QStringLiteral("<b>%1</b> %2 = #%3").arg(l.kind, l.name.toHtmlEscaped()).arg(l.value, 2, 16, QLatin1Char('0'));
    if (l.hasMoment)
        text += QStringLiteral("<br>%1:%2").arg(l.frame).arg(l.tinframe);
    if (l.pc >= 0)
        text += QStringLiteral(" · #%1 %2").arg(l.pc, 4, 16, QLatin1Char('0')).arg(l.text.toHtmlEscaped());
    if (!l.stop.isEmpty())
        text += QStringLiteral("<br>stopped: %1").arg(l.stop.toHtmlEscaped());
    return text;
}

/// endregion </Find block>

/// region <Watches block>

namespace
{
const QColor kWatchColor(0x7f, 0xd3, 0x9b);
}  // namespace

void TimelineView::SetWatches(Watches* watches)
{
    _watches = watches;
    if (_watches == nullptr)
        return;
    WantActivity();
    connect(_watches, &Watches::changed, this, [this] {
        WantActivity();  // the list became (non-)empty: the block drawn or gone
        updateGeometry();
        ScrollBlocksTo(_blocksScroll);
        BlocksChanged();
        NoteBlocksHeight();
    });
}

qint64 TimelineView::WatchesEnd() const
{
    if (_watches == nullptr || _watches->ReadTo() < 0)
        return -1;
    return _watches->ReadTo() + 1;
}

void TimelineView::PaintWatches(QPainter& p, const QRectF& content)
{
    const QVector<WatchDef>& list = _watches->List();
    const QVector<WatchSeries>& series = _watches->Series();
    const Position& pos = _session.GetPosition();
    const qint64 end = WatchesEnd();
    const QFont nameFont = theme::Mono(10);
    const QFontMetricsF nameMetrics(nameFont);
    for (int w = 0; w < list.size(); ++w)
    {
        const WatchDef& def = list[w];
        const double y = content.top() + 2 + w * kWatchRow;
        if (w % 2 == 1)
            p.fillRect(QRectF(_header, y, width() - _header, kWatchRow), theme::kGrid);
        if (_drag == Drag::Watch && w == _dragWatch)
            p.fillRect(QRectF(0, y, _header, kWatchRow), theme::kSelection);
        // The header: the name, the value at the playhead (the frame's start)
        qint64 value = 0;
        const bool known = _watches->ValueAt(w, pos.frame, value);
        const QString valueText = known ? def.Text(value) : QStringLiteral("…");
        p.setFont(nameFont);
        const double valueWidth = nameMetrics.horizontalAdvance(valueText);
        p.setPen(theme::kAccent);
        p.drawText(QRectF(26, y, _header - 32, kWatchRow), Qt::AlignVCenter | Qt::AlignRight, valueText);
        p.setPen(theme::kText);
        p.drawText(QRectF(26, y, _header - 40 - valueWidth, kWatchRow), Qt::AlignVCenter | Qt::AlignLeft,
                   nameMetrics.elidedText(def.name, Qt::ElideRight, static_cast<int>(_header - 40 - valueWidth)));

        const QRectF track(_header, y + 3, width() - _header, kWatchRow - 6);
        if (w >= series.size() || series[w].frames.isEmpty() || end < 0)
        {
            p.setFont(theme::Ui(10.5));
            p.setPen(theme::kDim2);
            const QString why = !_watches->Error().isEmpty() ? _watches->Error()
                                : pos.history                ? QStringLiteral("reading…")
                                                             : QStringLiteral("no history");
            p.drawText(track.adjusted(10, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, why);
            continue;
        }
        p.save();
        p.setClipRect(QRectF(_header, y, width() - _header, kWatchRow), Qt::IntersectClip);
        if (def.view == QLatin1String("graph"))
            PaintWatchGraph(p, w, track, end);
        else
            PaintWatchValues(p, w, track, end);
        p.restore();
    }
    // A drag in the header: where the watch lands, a line on the edge of the row it takes
    if (_drag == Drag::Watch && _dropWatch >= 0 && _dropWatch != _dragWatch)
    {
        const double edge = content.top() + 2 + (_dropWatch + (_dropWatch > _dragWatch ? 1 : 0)) * kWatchRow;
        p.fillRect(QRectF(6, edge - 1, width() - 6, 2), theme::kAccent);
    }
}

void TimelineView::PaintWatchValues(QPainter& p, int watch, const QRectF& track, qint64 end)
{
    // A logic analyzer's bus: a segment per run of one value, slanted at each change, the value inside when it fits;
    // runs narrower than kDense px join a hatched block
    constexpr double kDense = 4;
    const WatchDef& def = _watches->List()[watch];
    const WatchSeries& s = _watches->Series()[watch];
    const QColor line = kWatchColor;
    const QColor fill = theme::Alpha(kWatchColor, theme::IsDark() ? 40 : 60);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setFont(theme::Mono(9.5));
    const QFontMetricsF metrics(p.font());
    const double mid = track.center().y();
    double denseFrom = -1;
    double denseTo = -1;
    auto flushDense = [&] {
        if (denseFrom < 0)
            return;
        const QRectF r(denseFrom, track.top(), std::max(2.0, denseTo - denseFrom), track.height());
        p.fillRect(r, fill);
        p.fillRect(r, QBrush(theme::Alpha(line, 170), Qt::BDiagPattern));
        denseFrom = denseTo = -1;
    };
    const int first = std::max(0, s.RunAt(static_cast<qint64>(std::floor(FrameAt(_header)))));
    for (int i = first; i < s.frames.size(); ++i)
    {
        const qint64 from = s.frames[i];
        const qint64 to = i + 1 < s.frames.size() ? s.frames[i + 1] : end;
        if (to <= from)
            continue;
        const double x0 = XOf(static_cast<double>(from));
        const double x1 = XOf(static_cast<double>(to));
        if (x0 > width())
            break;
        if (x1 - x0 < kDense)
        {
            if (denseFrom < 0)
                denseFrom = x0;
            denseTo = x1;
            continue;
        }
        flushDense();
        const double slant = std::min(3.0, (x1 - x0) / 4);
        QPolygonF shape;
        shape << QPointF(x0, mid) << QPointF(x0 + slant, track.top() + 0.5) << QPointF(x1 - slant, track.top() + 0.5)
              << QPointF(x1, mid) << QPointF(x1 - slant, track.bottom() - 0.5) << QPointF(x0 + slant, track.bottom() - 0.5);
        p.setPen(QPen(line, 1));
        p.setBrush(fill);
        p.drawPolygon(shape);
        const QString text = def.Text(s.values[i]);
        // The text stays in view while the run is wider than the view
        const double left = std::max(x0 + slant + 2, static_cast<double>(_header) + 4);
        const double right = std::min(x1 - slant - 2, static_cast<double>(width()) - 4);
        if (right - left >= metrics.horizontalAdvance(text))
        {
            p.setPen(theme::kText);
            p.drawText(QRectF(left, track.top(), right - left, track.height()), Qt::AlignVCenter | Qt::AlignLeft, text);
        }
    }
    flushDense();
}

void TimelineView::PaintWatchGraph(QPainter& p, int watch, const QRectF& track, qint64 end)
{
    // A step line scaled to the value's range over what was read
    const WatchSeries& s = _watches->Series()[watch];
    const double span = static_cast<double>(s.max - s.min);
    auto yOf = [&](qint64 v) {
        return span <= 0 ? track.center().y()
                         : track.bottom() - 0.5 - (track.height() - 1) * static_cast<double>(v - s.min) / span;
    };
    QPainterPath path;
    const int first = std::max(0, s.RunAt(static_cast<qint64>(std::floor(FrameAt(_header)))));
    for (int i = first; i < s.frames.size(); ++i)
    {
        const qint64 to = i + 1 < s.frames.size() ? s.frames[i + 1] : end;
        const double x0 = std::max(XOf(static_cast<double>(s.frames[i])), static_cast<double>(_header) - 1);
        const double x1 = std::min(XOf(static_cast<double>(to)), static_cast<double>(width()) + 1);
        const double y = yOf(s.values[i]);
        if (path.isEmpty())
            path.moveTo(x0, y);
        else
            path.lineTo(x0, y);
        path.lineTo(x1, y);
        if (XOf(static_cast<double>(to)) > width())
            break;
    }
    if (path.isEmpty())
        return;
    QPainterPath area = path;
    area.lineTo(path.currentPosition().x(), track.bottom());
    area.lineTo(path.elementAt(0).x, track.bottom());
    area.closeSubpath();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillPath(area, theme::Alpha(kWatchColor, theme::IsDark() ? 35 : 50));
    p.strokePath(path, QPen(kWatchColor, 1.5));
}

QPair<int, int> TimelineView::WatchHit(const QPointF& at) const
{
    if (_watches == nullptr || !BlockDrawn(Block::Watches) || BlockFolded(Block::Watches) || at.y() < BlocksTop())
        return {-1, -1};
    const QRectF r = BlockRect(Block::Watches);
    const double y = at.y() - r.top() - kBlockTitle - 2;
    if (y < 0 || at.y() >= r.bottom())
        return {-1, -1};
    const int watch = static_cast<int>(y / kWatchRow);
    if (watch >= _watches->List().size())
        return {-1, -1};
    if (at.x() < _header || watch >= _watches->Series().size())
        return {watch, -1};
    // The nearest change within kReach px: its edge is at the start of the frame the value is new in
    constexpr double kReach = 5;
    const WatchSeries& s = _watches->Series()[watch];
    int best = -1;
    double bestDistance = kReach;
    const int around = s.RunAt(static_cast<qint64>(std::llround(FrameAt(at.x()))));
    for (int i = std::max(1, around - 2); i < s.frames.size() && i <= around + 3; ++i)
    {
        const double d = std::abs(XOf(static_cast<double>(s.frames[i])) - at.x());
        if (d <= bestDistance)
        {
            best = i;
            bestDistance = d;
        }
    }
    return {watch, best};
}

QString TimelineView::WatchText(int watch, int change, double frame) const
{
    const WatchDef& def = _watches->List()[watch];
    QString text = QStringLiteral("<b>%1</b> · %2%3")
                       .arg(def.name.toHtmlEscaped(), def.Where(), def.size == 2 ? QStringLiteral(" (word)") : QString());
    if (watch >= _watches->Series().size())
        return text;
    const WatchSeries& s = _watches->Series()[watch];
    if (change >= 1)
        return text + QStringLiteral("<br>%1 → %2 at the start of F %3 (written in F %4)<br>a click lands on the write")
                          .arg(def.Text(s.values[change - 1]), def.Text(s.values[change]))
                          .arg(s.frames[change])
                          .arg(s.frames[change] - 1);
    qint64 value = 0;
    const auto at = static_cast<qint64>(std::floor(frame));
    if (at < 0 || at >= WatchesEnd() || !s.At(at, value))
        return text;
    const int run = s.RunAt(at);
    const qint64 to = run + 1 < s.frames.size() ? s.frames[run + 1] - 1 : WatchesEnd() - 1;
    return text + QStringLiteral("<br>%1 over F %2 – %3").arg(def.Text(value)).arg(s.frames[run]).arg(to);
}

void TimelineView::GoToWrite(int watch, int change)
{
    if (_watches == nullptr || watch < 0 || watch >= _watches->Series().size())
        return;
    const WatchSeries& s = _watches->Series()[watch];
    if (change < 1 || change >= s.frames.size())
        return;
    const WatchDef& def = _watches->List()[watch];
    const qint64 frame = s.frames[change];
    if (def.space != QLatin1String("cpu") || _finder == nullptr)
    {
        _session.MoveTo(frame);
        return;
    }
    // The value is new at F's start: the write ran in F - 1. From that frame's start, the first write that changed it
    _session.SeekExact(frame - 1, 0);
    FindQuery query;
    query.kind = QStringLiteral("mem");
    query.addr = QStringLiteral("#%1").arg(def.address, 4, 16, QLatin1Char('0')).toUpper();
    query.cond = QStringLiteral("changed");
    query.word = def.size == 2;
    query.exact = true;
    _finder->Find(query, Finder::Mode::Next);
}

void TimelineView::EditWatch(int watch, const QString& address, const QString& space, int page)
{
    if (_watches == nullptr || watch >= _watches->List().size())
        return;
    const bool adding = watch < 0;
    if (adding && _watches->List().size() >= Watches::kMaxWatches)
    {
        QMessageBox::information(this, QStringLiteral("Add watch"),
                                 QStringLiteral("At most %1 watches: remove one first.").arg(Watches::kMaxWatches));
        return;
    }
    WatchDef def = adding ? WatchDef() : _watches->List()[watch];
    if (adding && !address.isEmpty())
    {
        qint64 a = 0;
        if (ParseNumber(address, a))
            def.address = static_cast<int>(a);
        if (!space.isEmpty())
        {
            def.space = space;
            def.page = page;
        }
    }
    QStringList taken;
    for (const WatchDef& w : _watches->List())
        if (adding || w.name != def.name)
            taken.append(w.name);
    if (!WatchDialog::Ask(this, def, taken, adding, _watches))
        return;
    if (adding)
    {
        _watches->Add(def);
        SetBlockShown(Block::Watches, true);
        SetBlockFolded(Block::Watches, false);
        SetExpanded(true);
        return;
    }
    _watches->Update(_watches->List()[watch].name, WatchChanges(_watches->List()[watch], def));
}

void TimelineView::MemoryCellMenu(const QPoint& global, int row)
{
    if (_memory == nullptr || row < 0 || row >= _memory->Grid().rows.size())
        return;
    const MemoryGrid& grid = _memory->Grid();
    const MemoryGrid::Row band = grid.rows[row];
    // The band's first byte: a CPU address; in the physical pages its RAM page and the offset in it (a ROM band: the
    // CPU address, the ROM sitting at #0000)
    const bool ram = grid.space == QLatin1String("ram") && band.page >= 0 && band.page != MemoryGrid::kRomPage;
    const QString space = ram ? QStringLiteral("ram") : QString();
    const int page = ram ? band.page : -1;
    const QString address = QStringLiteral("#%1").arg(band.from, 4, 16, QLatin1Char('0')).toUpper();
    const QString where = (ram ? QStringLiteral("RAM %1 ").arg(page) : QString()) + address;
    QMenu menu(this);
    QAction* title = menu.addAction(band.label);
    title->setEnabled(false);
    menu.addSeparator();
    if (_watches != nullptr)
        menu.addAction(QStringLiteral("Watch this band…  (%1)").arg(where), this,
                       [this, address, space, page] { EditWatch(-1, address, space, page); })
            ->setEnabled(_watches->List().size() < Watches::kMaxWatches);
    for (const FindQuery& query : BandSearches(row))
    {
        const QString text = query.kind == QLatin1String("mem")
                                 ? QStringLiteral("Find when it changes…  (%1)").arg(where)
                                 : QStringLiteral("Find code run in it…  (%1%2)")
                                       .arg(query.addr, query.addrTo.isEmpty() ? QString() : QStringLiteral("..") + query.addrTo);
        menu.addAction(text, this, [this, query] { emit findRequested(query); });
    }
    menu.exec(global);
}

bool TimelineView::StepMemoryBands(int steps)
{
    if (_memory == nullptr || steps == 0)
        return false;
    // The bands of the space drawn: over the CPU's 64 KB, or per page (the space the last answer has: a step resets
    // the grid, the next notch comes before the answer)
    const bool pages = _memory->AnsweredSpace() == QLatin1String("ram");
    const int now = pages ? _memory->PageRows() : _memory->Rows();
    const int least = pages ? kMinPageBands : kMinBands;
    const int most = pages ? kMaxPageBands : kMaxBands;
    int rows = now;
    for (int i = 0; i < std::abs(steps); ++i)
        rows = steps > 0 ? std::min(most, rows * 2) : std::max(least, rows / 2);
    if (rows == now)
        return false;
    QSettings().setValue(pages ? QStringLiteral("timeline/memory/pageRows") : QStringLiteral("timeline/memory/rows"), rows);
    if (pages)
        _memory->SetPageRows(rows);
    else
        _memory->SetRows(rows);
    return true;
}

QVector<FindQuery> TimelineView::BandSearches(int row) const
{
    QVector<FindQuery> searches;
    if (_memory == nullptr || row < 0 || row >= _memory->Grid().rows.size())
        return searches;
    const MemoryGrid& grid = _memory->Grid();
    const MemoryGrid::Row& band = grid.rows[row];
    const bool ram = grid.space == QLatin1String("ram") && band.page >= 0 && band.page != MemoryGrid::kRomPage;
    const bool rom = grid.space == QLatin1String("ram") && band.page == MemoryGrid::kRomPage;
    const auto hex = [](quint32 v) { return QStringLiteral("#%1").arg(v, 4, 16, QLatin1Char('0')).toUpper(); };
    // Its first byte changing (ROM does not change), every write (exact: the hit is the write, with its instruction):
    // a page's band in that page wherever it is mapped (the offset is the address in its 16 KB)
    if (!rom)
    {
        FindQuery changed;
        changed.kind = QStringLiteral("mem");
        changed.addr = hex(band.from);
        changed.page = ram ? QString::number(band.page) : QString();
        changed.cond = QStringLiteral("changed");
        changed.exact = true;
        searches.append(changed);
    }
    // Code run in it, found by the CPU address: a RAM page's band has none (where the page sits differs by machine and
    // moment)
    if (!ram)
    {
        FindQuery ran;
        ran.kind = QStringLiteral("exec");
        ran.addr = hex(band.from);
        ran.addrTo = band.to > band.from ? hex(band.to) : QString();
        ran.page = rom ? QStringLiteral("rom") : QString();
        searches.append(ran);
    }
    return searches;
}

bool TimelineView::AskWhyWatch(int watch, int byte)
{
    if (_why == nullptr || _watches == nullptr || watch < 0 || watch >= _watches->List().size())
        return false;
    const WatchDef& def = _watches->List()[watch];
    if (def.space != QLatin1String("cpu") || byte < 0 || byte >= def.size)
        return false;
    WhyTarget target;
    target.memory = true;
    target.addr = (def.address + byte) & 0xFFFF;
    _why->Ask(target);  // at the playhead
    return true;
}

void TimelineView::WatchMenu(const QPoint& global, int watch)
{
    if (_watches == nullptr || watch < 0 || watch >= _watches->List().size())
        return;
    const WatchDef def = _watches->List()[watch];
    const int count = static_cast<int>(_watches->List().size());
    QMenu menu(this);
    QAction* title = menu.addAction(QStringLiteral("%1 · %2").arg(def.name, def.Where()));
    title->setEnabled(false);
    menu.addSeparator();
    // Why: the cause chain of the value at the playhead (a word: one byte per call). A memory page's watch has none:
    // the chain names a byte by its CPU address
    if (_why != nullptr)
    {
        qint64 value = 0;
        const QString shown = _watches->ValueAt(watch, _session.GetPosition().frame, value)
                                  ? QStringLiteral(" = %1").arg(def.Text(value))
                                  : QString();
        const bool cpu = def.space == QLatin1String("cpu");
        for (int byte = 0; byte < (cpu ? def.size : 1); ++byte)
        {
            const QString part = def.size == 2 && cpu ? (byte == 0 ? QStringLiteral("  (low byte)") : QStringLiteral("  (high byte)"))
                                                      : QString();
            QAction* why = menu.addAction(QStringLiteral("Why is %1%2 here?%3").arg(def.name, shown, part), this,
                                          [this, watch, byte] { AskWhyWatch(watch, byte); });
            if (!cpu)
            {
                why->setText(QStringLiteral("Why is %1%2 here?  (CPU watches only)").arg(def.name, shown));
                why->setEnabled(false);
            }
        }
        menu.addSeparator();
    }
    menu.addAction(QStringLiteral("Edit…"), this, [this, watch] { EditWatch(watch); });
    const bool graph = def.view == QLatin1String("graph");
    menu.addAction(graph ? QStringLiteral("Show as values") : QStringLiteral("Show as graph"), this, [this, def, graph] {
        _watches->Update(def.name, QJsonObject{{"view", graph ? QStringLiteral("values") : QStringLiteral("graph")}});
    });
    QMenu* format = menu.addMenu(QStringLiteral("Format"));
    for (const char* f : {"dec", "hex", "bin"})
    {
        QAction* a = format->addAction(QLatin1String(f));
        a->setCheckable(true);
        a->setChecked(def.format == QLatin1String(f));
        connect(a, &QAction::triggered, this,
                [this, name = def.name, f] { _watches->Update(name, QJsonObject{{"format", QLatin1String(f)}}); });
    }
    menu.addSeparator();
    menu.addAction(QStringLiteral("Move up"), this, [this, name = def.name, watch] { _watches->Move(name, watch - 1); })
        ->setEnabled(watch > 0);
    menu.addAction(QStringLiteral("Move down"), this, [this, name = def.name, watch] { _watches->Move(name, watch + 1); })
        ->setEnabled(watch + 1 < count);
    menu.addSeparator();
    menu.addAction(QStringLiteral("Add watch…"), this, [this] { EditWatch(-1); })->setEnabled(count < Watches::kMaxWatches);
    menu.addAction(QStringLiteral("Remove"), this, [this, name = def.name] { _watches->Remove(name); });
    menu.exec(global);
}

/// endregion </Watches block>

}  // namespace studio
