#include "widgets/panels.h"

#include "emulator/video/displaygeometry.h"

#include "model/session.h"
#include "net/connection.h"
#include "widgets/tageditor.h"
#include "widgets/theme.h"

#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QSplitter>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <cmath>

namespace studio
{
namespace
{
constexpr double kCaption = 30;

void Caption(QPainter& p, const QRectF& row, const QString& title, const QString& subtitle, const QString& right)
{
    QFont bold = theme::Mono(10.5, QFont::Bold);
    bold.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
    p.setFont(bold);
    p.setPen(theme::kText);
    p.drawText(row.adjusted(12, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, title);
    const double titleWidth = p.fontMetrics().horizontalAdvance(title);
    QFont light = theme::Mono(10.5);
    light.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
    p.setFont(light);
    p.setPen(theme::kDim);
    p.drawText(row.adjusted(12 + titleWidth + 8, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, subtitle);
    p.drawText(row.adjusted(0, 0, -12, 0), Qt::AlignVCenter | Qt::AlignRight, right);
}

/// A rounded chip with a text; returns its right edge
/// Sets a widget's accessible description when it changed (a screen reader announces each change)
void Describe(QWidget* widget, const QString& text)
{
    if (widget->accessibleDescription() != text)
        widget->setAccessibleDescription(text);
}

/// "main" or the active branch's name
QString ActiveBranchName(const Session& session)
{
    for (const Branch& b : session.Branches())
        if (b.active)
            return DisplayName(b.name);
    return QStringLiteral("main");
}

double Chip(QPainter& p, double x, double cy, const QString& text, const QColor& fg, const QColor& border,
            const QColor& dot = QColor())
{
    p.setFont(theme::Mono(11));
    const double w = p.fontMetrics().horizontalAdvance(text) + 18 + (dot.isValid() ? 12 : 0);
    const QRectF chip(x, cy - 11, w, 22);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(border, 1));
    p.setBrush(theme::kPanel2);
    p.drawRoundedRect(chip.adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
    double tx = x + 9;
    if (dot.isValid())
    {
        p.setPen(Qt::NoPen);
        p.setBrush(dot);
        p.drawEllipse(QPointF(tx + 3, cy), 3.2, 3.2);
        tx += 12;
    }
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(fg);
    p.drawText(QRectF(tx, chip.top(), w, chip.height()), Qt::AlignVCenter | Qt::AlignLeft, text);
    return chip.right();
}
}  // namespace

/// region <Monitor>

Monitor::Monitor(Session& session, QWidget* parent) : QWidget(parent), _session(session)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAccessibleName(QStringLiteral("Program monitor"));
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kPictureChange | Session::kPositionChange | Session::kAttachedChange))
            update();
        if (changes & (Session::kPositionChange | Session::kAttachedChange))
        {
            const Position& pos = _session.GetPosition();
            Describe(this, pos.valid ? QStringLiteral("the machine's screen at frame %1").arg(pos.frame)
                                     : QStringLiteral("no picture"));
        }
    });
}

QSize Monitor::sizeHint() const
{
    return {760, 520};
}

void Monitor::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kPanel);
    const Position& pos = _session.GetPosition();
    Caption(p, QRectF(0, 0, width(), kCaption), QStringLiteral("PROGRAM"), QStringLiteral("· THE MACHINE"),
            _session.PictureFrame() >= 0 ? QStringLiteral("F %1").arg(_session.PictureFrame()) : QString());
    const QRectF area(10, kCaption, width() - 20, height() - kCaption - 30);
    p.fillRect(area, theme::kCanvas);
    const QImage& image = _session.Picture();
    if (!image.isNull() && _session.Attached())
    {
        // The shape the emulator's window draws the picture in: the CRT's 352:288 frame (352x304 of an overscan
        // viewport -> 372x304), scaled to the largest that fits the panel, the aspect kept (owner, 2026-12-04: the whole
        // container, not the largest integer scale); nearest neighbour
        const DisplayGeometry::Size shape = DisplayGeometry::DisplayFrame(static_cast<uint16_t>(image.width()),
                                                                          static_cast<uint16_t>(image.height()));
        const double w = shape.width > 0 ? shape.width : image.width();
        const double h = shape.height > 0 ? shape.height : image.height();
        const double fit = std::min(area.width() / w, area.height() / h);
        const QSizeF size(w * fit, h * fit);
        const QRectF target(std::round(area.center().x() - size.width() / 2),
                            std::round(area.center().y() - size.height() / 2), size.width(), size.height());
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(target, image);
    }
    else
    {
        p.setFont(theme::Ui(13, QFont::Medium));
        p.setPen(theme::kDim2);
        p.drawText(area, Qt::AlignCenter, _session.Attached() ? QStringLiteral("No picture yet") : QStringLiteral("Not attached"));
    }
    // Footer: where the machine stands
    p.setFont(theme::Mono(11));
    p.setPen(theme::kDim);
    const QRectF footer(12, height() - 30, width() - 24, 30);
    QString left;
    if (pos.valid)
    {
        left = QStringLiteral("%1 · F %2 · %3")
                   .arg(DisplayName(pos.branchName))
                   .arg(theme::Grouped(pos.frame))
                   .arg(theme::Time(pos.frame, pos.fps));
    }
    p.drawText(footer, Qt::AlignVCenter | Qt::AlignLeft, left);
    if (pos.valid)
    {
        const qint64 toEnd = std::max<qint64>(0, pos.end - pos.frame);
        p.drawText(footer, Qt::AlignVCenter | Qt::AlignRight,
                   QStringLiteral("%1 · %2 s to the end").arg(pos.state).arg(static_cast<double>(toEnd) / pos.fps, 0, 'f', 2));
    }
}

/// endregion </Monitor>

/// region <Inspector>

Inspector::Inspector(Session& session, QWidget* parent) : QWidget(parent), _session(session)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(true);
    setMinimumWidth(kMinWidth);
    _expandedWidth = std::max(kMinWidth, QSettings().value(QStringLiteral("inspector/width"), 520).toInt());
    setAccessibleName(QStringLiteral("Inspector"));
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kBranchesChange | Session::kAttachedChange))
            Describe(this, QStringLiteral("branch %1").arg(ActiveBranchName(_session)));
    });
    if (QSettings().value(QStringLiteral("inspector/collapsed"), false).toBool())
        QTimer::singleShot(0, this, [this] { SetCollapsed(true); });  // once the splitter holds it
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kBranchesChange | Session::kPositionChange | Session::kAttachedChange))
            update();
    });
}

QSize Inspector::sizeHint() const
{
    return {_collapsed ? kStripWidth : _expandedWidth, 520};
}

QSize Inspector::minimumSizeHint() const
{
    return {_collapsed ? kStripWidth : kMinWidth, 0};
}

void Inspector::SetCollapsed(bool collapsed)
{
    auto* splitter = qobject_cast<QSplitter*>(parentWidget());
    if (collapsed == _collapsed)
        return;
    const int index = splitter != nullptr ? splitter->indexOf(this) : -1;
    QList<int> sizes = splitter != nullptr ? splitter->sizes() : QList<int>();
    if (collapsed)
        _expandedWidth = std::max(kMinWidth, width());
    _collapsed = collapsed;
    _tabHover = false;
    // Folded: a fixed strip the splitter cannot widen; unfolded: back to the width it had, never under the minimum
    setMinimumWidth(collapsed ? kStripWidth : kMinWidth);
    setMaximumWidth(collapsed ? kStripWidth : QWIDGETSIZE_MAX);
    if (index > 0 && sizes.size() > index)
    {
        const int total = sizes[index - 1] + sizes[index];
        const int mine = collapsed ? kStripWidth : std::min(_expandedWidth, std::max(kMinWidth, total - 200));
        sizes[index] = mine;
        sizes[index - 1] = total - mine;
        splitter->setSizes(sizes);
    }
    QSettings settings;
    settings.setValue(QStringLiteral("inspector/collapsed"), collapsed);
    settings.setValue(QStringLiteral("inspector/width"), _expandedWidth);
    updateGeometry();
    update();
}

QRectF Inspector::TabRect() const
{
    // Top right: the same place folded and unfolded, a second click needs no aim
    return {width() - kStripWidth + 5.0, 5.0, kStripWidth - 10.0, kCaption - 10.0};
}

void Inspector::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (!_collapsed && width() >= kMinWidth && event->oldSize().width() > 0)
    {
        _expandedWidth = width();
        QSettings().setValue(QStringLiteral("inspector/width"), _expandedWidth);
    }
}

void Inspector::mousePressEvent(QMouseEvent* event)
{
    // Folded, the whole strip unfolds it; unfolded, the tab folds it
    if (event->button() == Qt::LeftButton && (_collapsed || TabRect().contains(event->position())))
        SetCollapsed(!_collapsed);
    else if (event->button() == Qt::LeftButton && !_collapsed && _tagsRow.contains(event->position()))
    {
        for (const Branch& b : _session.Branches())
            if (b.active)
                TagPopup::Open(this, mapToGlobal(_tagsRow.bottomLeft().toPoint() + QPoint(120, 2)),
                               QStringLiteral("Tags of \"%1\"").arg(DisplayName(b.name)), b.tags, 0,
                               [this, id = b.id](const QStringList& tags) { _session.SetBranchTags(id, tags); });
    }
    else if (event->button() == Qt::RightButton && !_collapsed && event->position().y() < _branchRowsBottom)
    {
        for (const Branch& b : _session.Branches())
            if (b.active)
                emit branchMenuRequested(b.id, event->globalPosition().toPoint());
    }
}

void Inspector::mouseMoveEvent(QMouseEvent* event)
{
    const bool hover = _collapsed || TabRect().contains(event->position());
    const bool tags = !_collapsed && _tagsRow.contains(event->position());
    if (hover != _tabHover || tags != _tagsHover)
    {
        _tabHover = hover;
        _tagsHover = tags;
        setCursor(hover || tags ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void Inspector::leaveEvent(QEvent*)
{
    if (_tabHover || _tagsHover)
    {
        _tabHover = false;
        _tagsHover = false;
        unsetCursor();
        update();
    }
}

void Inspector::PaintTab(QPainter& p)
{
    const QRectF tab = TabRect();
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(_tabHover ? theme::kLine2 : theme::kWellLine, 1));
    p.setBrush(_tabHover ? theme::kButtonHover : theme::kWell);
    p.drawRoundedRect(tab.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
    // A chevron toward where the panel goes: right folds it away, left brings it back
    const QPointF c = tab.center();
    const double d = _collapsed ? -1.0 : 1.0;
    QPainterPath chevron;
    chevron.moveTo(c.x() - 2.0 * d, c.y() - 4.0);
    chevron.lineTo(c.x() + 2.0 * d, c.y());
    chevron.lineTo(c.x() - 2.0 * d, c.y() + 4.0);
    p.setPen(QPen(_tabHover ? theme::kText : theme::kDim, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(chevron);
    p.restore();
}

void Inspector::PaintStrip(QPainter& p)
{
    p.fillRect(rect(), _tabHover ? theme::Alpha(theme::kButtonHover, 120) : theme::kPanel);
    PaintTab(p);
    // The panel's name down the strip, read bottom to top
    QFont bold = theme::Mono(10.5, QFont::Bold);
    bold.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
    p.save();
    p.setFont(bold);
    p.setPen(_tabHover ? theme::kText : theme::kDim);
    p.translate(width() / 2.0, kCaption + 8);
    p.rotate(90);
    p.drawText(QRectF(0, -10, 200, 20), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("INSPECTOR"));
    p.restore();
}

void Inspector::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    if (_collapsed)
    {
        PaintStrip(p);
        return;
    }
    p.fillRect(rect(), theme::kPanel);
    Caption(p, QRectF(0, 0, width(), kCaption), QStringLiteral("INSPECTOR"), QString(), QString());
    PaintTab(p);
    const Branch* active = nullptr;
    for (const Branch& b : _session.Branches())
        if (b.active)
            active = &b;
    const Position& pos = _session.GetPosition();
    double y = kCaption + 6;
    _tagsRow = QRectF();
    auto row = [&](const QString& key, const QString& value, bool mono, const QColor& color = theme::kText,
                   int weight = QFont::Normal) {
        p.setFont(theme::Ui(12.5));
        p.setPen(theme::kDim);
        p.drawText(QRectF(12, y, 120, 22), Qt::AlignVCenter | Qt::AlignLeft, key);
        p.setFont(mono ? theme::Mono(12, weight) : theme::Ui(12.5, weight));
        p.setPen(color);
        const QString text = p.fontMetrics().elidedText(value, Qt::ElideRight, std::max(20, width() - 150));
        p.drawText(QRectF(132, y, width() - 144, 22), Qt::AlignVCenter | Qt::AlignLeft, text);
        y += 23;
    };
    if (!_session.Attached() || !pos.valid)
    {
        p.setFont(theme::Ui(12.5));
        p.setPen(theme::kDim2);
        p.drawText(QRectF(12, y, width() - 24, 22), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("Nothing attached"));
        return;
    }
    if (active)
    {
        const QColor own = theme::BranchColor(active->color, active->parent < 0);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(own);
        p.drawRoundedRect(QRectF(122, y + 4, 4, 14), 1.5, 1.5);  // the branch's color, a bar left of its name (as in the tree)
        p.setRenderHint(QPainter::Antialiasing, false);
        row(QStringLiteral("Branch"), DisplayName(active->name), false, theme::kText, QFont::DemiBold);
        if (active->forkFrame >= 0)
        {
            QString parent = QStringLiteral("main");
            for (const Branch& b : _session.Branches())
                if (b.id == active->parent)
                    parent = DisplayName(b.name);
            row(QStringLiteral("Forked"), QStringLiteral("%1 · F %2 · %3")
                                              .arg(parent)
                                              .arg(theme::Grouped(active->forkFrame))
                                              .arg(theme::Time(active->forkFrame, pos.fps)),
                true);
        }
        row(QStringLiteral("Length"), QStringLiteral("%1 frames · %2 s")
                                          .arg(theme::Grouped(active->length))
                                          .arg(static_cast<double>(active->length) / pos.fps, 0, 'f', 2),
            true);
        if (!active->createdBy.isEmpty())
            row(QStringLiteral("Created by"),
                active->reason.isEmpty() ? active->createdBy : active->createdBy + QStringLiteral(" · ") + active->reason, true);
        // Always listed, so the right-click menu that edits them is where they are
        // Tags as chips; a click edits them in place
        _tagsRow = QRectF(4, y, width() - 8, 22);
        if (_tagsHover)
        {
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(theme::Alpha(theme::kButtonHover, 160));
            p.drawRoundedRect(_tagsRow, 5, 5);
            p.setRenderHint(QPainter::Antialiasing, false);
        }
        if (active->tags.isEmpty())
            row(QStringLiteral("Tags"), _tagsHover ? QStringLiteral("add a tag…") : QStringLiteral("—"), true,
                theme::kDim2);
        else
        {
            p.setFont(theme::Ui(12.5));
            p.setPen(theme::kDim);
            p.drawText(QRectF(12, y, 120, 22), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("Tags"));
            TagChips::PaintRow(p, active->tags, 132, width() - 12, y + 11);
            y += 23;
        }
        row(QStringLiteral("Note"), active->note.isEmpty() ? QStringLiteral("—") : active->note.simplified(), false,
            active->note.isEmpty() ? theme::kDim2 : theme::kText);
        row(QStringLiteral("Children"), QString::number(active->children), true);
        row(QStringLiteral("Pinned"), active->pinned ? QStringLiteral("yes") : QStringLiteral("no"), true,
            active->pinned ? theme::kAccent : theme::kDim2);
    }
    else
        row(QStringLiteral("Branch"), QStringLiteral("main"), false, theme::kText, QFont::DemiBold);
    _branchRowsBottom = y;

    y += 10;
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(12, y), QPointF(width() - 12, y));
    y += 10;
    Caption(p, QRectF(0, y, width(), 24), QStringLiteral("SESSION"), QString(), QString());
    y += 28;
    row(QStringLiteral("History"), QStringLiteral("F %1 – %2 · %3 s")
                                       .arg(theme::Grouped(pos.first))
                                       .arg(theme::Grouped(pos.end))
                                       .arg(static_cast<double>(pos.end - pos.first) / pos.fps, 0, 'f', 2),
        true);
    row(QStringLiteral("Branches"), QString::number(std::max<qsizetype>(1, _session.Branches().size())), true);
    row(QStringLiteral("State"), pos.state, true, pos.state == QLatin1String("recording") ? theme::kRecord : theme::kText);
}

/// endregion </Inspector>

/// region <HeaderStrip>

HeaderStrip::HeaderStrip(Session& session, StudioConnection& connection, QWidget* parent)
    : QWidget(parent), _session(session), _connection(connection)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(true);
    setAccessibleName(QStringLiteral("TTD Studio header"));
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kAttachedChange | Session::kPositionChange | Session::kBranchesChange | Session::kRunStateChange | Session::kConnectionChange))
            update();
        if (changes & (Session::kAttachedChange | Session::kRunStateChange | Session::kConnectionChange))
        {
            QString text = _session.Attached() ? QStringLiteral("instance %1").arg(_session.InstanceLabel())
                                               : QStringLiteral("no instance");
            if (_session.GetPosition().valid)
                text += QStringLiteral(", %1").arg(_session.GetPosition().state);
            text += _connection.IsOpen() ? QStringLiteral(", connected to %1").arg(_connection.Url())
                                         : QStringLiteral(", not connected");
            Describe(this, text);
        }
    });
}

QSize HeaderStrip::sizeHint() const
{
    return {1200, 40};
}

void HeaderStrip::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kCanvas);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, height() - 0.5), QPointF(width(), height() - 0.5));
    const double cy = height() / 2.0;
    p.setFont(theme::Ui(13.5, QFont::DemiBold));
    p.setPen(theme::kText);
    p.drawText(QRectF(16, 0, 120, height()), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("TTD Studio"));
    double x = 16 + p.fontMetrics().horizontalAdvance(QStringLiteral("TTD Studio")) + 14;
    if (_session.Attached())
    {
        x = Chip(p, x, cy, QStringLiteral("instance %1").arg(_session.InstanceLabel()), theme::kText, theme::kLine2) + 8;
        x = Chip(p, x, cy, QStringLiteral("%1 branches").arg(std::max<qsizetype>(1, _session.Branches().size())),
                 theme::kText, theme::kLine2) + 8;
        const Position& pos = _session.GetPosition();
        if (pos.valid)
        {
            const bool recording = pos.state == QLatin1String("recording");
            const QString state = _session.MachineRunning() ? QStringLiteral("running · %1").arg(pos.state) : pos.state;
            Chip(p, x, cy, state, recording ? theme::kRecordText : theme::kText,
                 recording ? theme::kRecordLine : theme::kLine2, recording ? theme::kRecord : theme::kDim2);
        }
    }
    // Right: the connection
    const bool open = _connection.IsOpen();
    QString text = _connection.Url();
    // The round trip in a fixed three-digit field (mono font): the chip neither jumps nor resizes as it changes
    if (open)
    {
        const qint64 ms = _connection.LastRoundTripMs();
        text += ms >= 0 ? QStringLiteral(" · %1 ms").arg(std::min<qint64>(ms, 999), 3, 10, QLatin1Char(' '))
                        : QStringLiteral(" · --- ms");
    }
    p.setFont(theme::Mono(11));
    const double w = p.fontMetrics().horizontalAdvance(text) + 30;
    const double connectionLeft = width() - w - 16;
    Chip(p, connectionLeft, cy, text, open ? theme::kText : theme::kDim, theme::kLine2, open ? theme::kOk : theme::kWarn);

    // The theme switch, a segmented control left of the connection
    static const theme::Mode kModes[3] = {theme::Mode::System, theme::Mode::Light, theme::Mode::Dark};
    p.setFont(theme::Mono(11));
    double segments = 0;
    double widths[3];
    for (int i = 0; i < 3; ++i)
    {
        widths[i] = p.fontMetrics().horizontalAdvance(theme::ModeName(kModes[i])) + 18;
        segments += widths[i];
    }
    double sx = connectionLeft - 14 - segments;
    const QRectF frame(sx, cy - 11, segments, 22);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(theme::kLine2, 1));
    p.setBrush(theme::kPanel2);
    p.drawRoundedRect(frame.adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
    for (int i = 0; i < 3; ++i)
    {
        _themeRects[i] = QRectF(sx, frame.top(), widths[i], frame.height());
        const bool current = theme::CurrentMode() == kModes[i];
        if (current || i == _themeHover)
        {
            p.setPen(Qt::NoPen);
            p.setBrush(current ? theme::Alpha(theme::kAccent, theme::IsDark() ? 46 : 60) : theme::kButtonHover);
            p.drawRoundedRect(_themeRects[i].adjusted(2, 2, -2, -2), 3.5, 3.5);
        }
        p.setPen(current ? theme::kAccent : (i == _themeHover ? theme::kText : theme::kDim));
        p.drawText(_themeRects[i], Qt::AlignCenter, theme::ModeName(kModes[i]));
        sx += widths[i];
    }

    // The ? button: the keyboard and mouse card
    _helpRect = QRectF(frame.left() - 10 - 28, frame.top(), 28, frame.height());
    p.setPen(QPen(_helpHover ? theme::kLine2 : theme::kLine, 1));
    p.setBrush(_helpHover ? theme::kButtonHover : theme::kPanel2);
    p.drawRoundedRect(_helpRect.adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
    theme::DrawIcon(p, QStringLiteral("help"), _helpRect, 16, _helpHover ? theme::kText : theme::kDim);
    p.setRenderHint(QPainter::Antialiasing, false);
}

QVector<PaintedControl> HeaderStrip::AccessibleControls() const
{
    static const theme::Mode kModes[3] = {theme::Mode::System, theme::Mode::Light, theme::Mode::Dark};
    QVector<PaintedControl> controls;
    PaintedControl help;
    help.name = QStringLiteral("Keyboard and mouse");
    help.keys = QStringLiteral("?, F1");
    help.rect = _helpRect.toAlignedRect();
    help.press = [this] { emit const_cast<HeaderStrip*>(this)->helpRequested(); };
    controls.append(help);
    for (int i = 0; i < 3; ++i)
    {
        PaintedControl c;
        c.name = QStringLiteral("Theme: %1").arg(theme::ModeName(kModes[i]));
        c.role = QAccessible::RadioButton;
        c.rect = _themeRects[i].toAlignedRect();
        c.checkable = true;
        c.checked = theme::CurrentMode() == kModes[i];
        c.press = [this, mode = kModes[i]] { emit const_cast<HeaderStrip*>(this)->themeRequested(mode); };
        controls.append(std::move(c));
    }
    return controls;
}

bool HeaderStrip::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip)
    {
        auto* help = static_cast<QHelpEvent*>(event);
        if (_helpRect.contains(help->pos()))
            QToolTip::showText(help->globalPos(), QStringLiteral("Keyboard and mouse (? / F1)"), this);
        else
            QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

void HeaderStrip::mousePressEvent(QMouseEvent* event)
{
    static const theme::Mode kModes[3] = {theme::Mode::System, theme::Mode::Light, theme::Mode::Dark};
    if (event->button() != Qt::LeftButton)
        return;
    for (int i = 0; i < 3; ++i)
        if (_themeRects[i].contains(event->position()))
            emit themeRequested(kModes[i]);
    if (_helpRect.contains(event->position()))
        emit helpRequested();
}

void HeaderStrip::mouseMoveEvent(QMouseEvent* event)
{
    int hover = -1;
    for (int i = 0; i < 3; ++i)
        if (_themeRects[i].contains(event->position()))
            hover = i;
    const bool help = _helpRect.contains(event->position());
    if (hover != _themeHover || help != _helpHover)
    {
        _themeHover = hover;
        _helpHover = help;
        setCursor(hover >= 0 || help ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void HeaderStrip::leaveEvent(QEvent*)
{
    _themeHover = -1;
    _helpHover = false;
    update();
}

/// endregion </HeaderStrip>

/// region <StatusLine>

StatusLine::StatusLine(Session& session, StudioConnection& connection, QWidget* parent)
    : QWidget(parent), _session(session), _connection(connection)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAccessibleName(QStringLiteral("Status"));
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kAttachedChange | Session::kPositionChange | Session::kBranchesChange | Session::kErrorChange | Session::kConnectionChange))
        {
            update();
            // The state only: the position is the transport's (announcing it 50 times a second helps no one)
            Describe(this, RightText().first);
        }
    });
}

QString StatusLine::LeftText() const
{
    const Position& pos = _session.GetPosition();
    if (!pos.valid)
        return {};
    const qint64 toEnd = pos.end - pos.frame;
    return QStringLiteral("position %1 s (%2 s to the end)    history %3 frames    %4 branches")
        .arg(static_cast<double>(pos.frame) / pos.fps, 0, 'f', 2)
        .arg(static_cast<double>(std::max<qint64>(0, toEnd)) / pos.fps, 0, 'f', 2)
        .arg(theme::Grouped(pos.end - pos.first))
        .arg(std::max<qsizetype>(1, _session.Branches().size()));
}

std::pair<QString, bool> StatusLine::RightText() const
{
    if (!_session.LastError().isEmpty())
        return {_session.LastError(), false};
    if (!_connection.IsOpen())
        return {_connection.LastError().isEmpty() ? QStringLiteral("connecting…")
                                                  : QStringLiteral("reconnecting: %1").arg(_connection.LastError()),
                false};
    return {_session.Attached() ? QStringLiteral("● connected") : QStringLiteral("● connected, no instance"), true};
}

QSize StatusLine::sizeHint() const
{
    return {1200, 28};
}

void StatusLine::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kCanvas);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, 0.5), QPointF(width(), 0.5));
    p.setFont(theme::Mono(11));
    p.setPen(theme::kDim);
    p.drawText(QRectF(16, 0, width() / 2.0, height()), Qt::AlignVCenter | Qt::AlignLeft, LeftText());
    const auto [right, ok] = RightText();
    p.setPen(ok ? theme::kOk : theme::kWarn);
    const QString text = p.fontMetrics().elidedText(right, Qt::ElideLeft, std::max(40, width() / 2 - 32));
    p.drawText(QRectF(width() / 2.0, 0, width() / 2.0 - 16, height()), Qt::AlignVCenter | Qt::AlignRight, text);
}

/// endregion </StatusLine>

}  // namespace studio
