#include "widgets/panels.h"

#include "model/session.h"
#include "net/connection.h"
#include "widgets/theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QTimer>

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
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kPictureChange | Session::kPositionChange | Session::kAttachedChange))
            update();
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
        // Integer scale when it fits (crisp pixels), else the largest fit; nearest neighbour either way
        const double fit = std::min(area.width() / image.width(), area.height() / image.height());
        const double scale = fit >= 1.0 ? std::floor(fit) : fit;
        const QSizeF size(image.width() * scale, image.height() * scale);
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
                   .arg(pos.branchName.isEmpty() ? QStringLiteral("trunk") : pos.branchName)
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
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kBranchesChange | Session::kPositionChange | Session::kAttachedChange))
            update();
    });
}

QSize Inspector::sizeHint() const
{
    return {520, 520};
}

void Inspector::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kPanel);
    Caption(p, QRectF(0, 0, width(), kCaption), QStringLiteral("INSPECTOR"), QString(), QString());
    const Branch* active = nullptr;
    for (const Branch& b : _session.Branches())
        if (b.active)
            active = &b;
    const Position& pos = _session.GetPosition();
    double y = kCaption + 6;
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
        row(QStringLiteral("Branch"), active->name.isEmpty() ? QStringLiteral("trunk") : active->name, false,
            theme::kText, QFont::DemiBold);
        if (active->forkFrame >= 0)
        {
            QString parent = QStringLiteral("trunk");
            for (const Branch& b : _session.Branches())
                if (b.id == active->parent)
                    parent = b.name.isEmpty() ? QStringLiteral("trunk") : b.name;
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
        if (!active->tags.isEmpty())
            row(QStringLiteral("Tags"), active->tags.join(QStringLiteral(", ")), true);
        if (!active->note.isEmpty())
            row(QStringLiteral("Note"), active->note, false);
        row(QStringLiteral("Children"), QString::number(active->children), true);
        if (active->pinned)
            row(QStringLiteral("Pinned"), QStringLiteral("yes"), true, theme::kAccent);
    }
    else
        row(QStringLiteral("Branch"), QStringLiteral("trunk"), false, theme::kText, QFont::DemiBold);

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
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kAttachedChange | Session::kPositionChange | Session::kBranchesChange | Session::kRunStateChange | Session::kConnectionChange))
            update();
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
    if (open && _connection.LastRoundTripMs() >= 0)
        text += QStringLiteral(" · %1 ms").arg(_connection.LastRoundTripMs());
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
    p.setRenderHint(QPainter::Antialiasing, false);
}

void HeaderStrip::mousePressEvent(QMouseEvent* event)
{
    static const theme::Mode kModes[3] = {theme::Mode::System, theme::Mode::Light, theme::Mode::Dark};
    if (event->button() != Qt::LeftButton)
        return;
    for (int i = 0; i < 3; ++i)
        if (_themeRects[i].contains(event->position()))
            emit themeRequested(kModes[i]);
}

void HeaderStrip::mouseMoveEvent(QMouseEvent* event)
{
    int hover = -1;
    for (int i = 0; i < 3; ++i)
        if (_themeRects[i].contains(event->position()))
            hover = i;
    if (hover != _themeHover)
    {
        _themeHover = hover;
        setCursor(hover >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void HeaderStrip::leaveEvent(QEvent*)
{
    _themeHover = -1;
    update();
}

/// endregion </HeaderStrip>

/// region <StatusLine>

StatusLine::StatusLine(Session& session, StudioConnection& connection, QWidget* parent)
    : QWidget(parent), _session(session), _connection(connection)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kAttachedChange | Session::kPositionChange | Session::kBranchesChange | Session::kErrorChange | Session::kConnectionChange))
            update();
    });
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
    const Position& pos = _session.GetPosition();
    QString left;
    if (pos.valid)
    {
        const qint64 toEnd = pos.end - pos.frame;
        left = QStringLiteral("position %1 s (%2 s to the end)    history %3 frames    %4 branches")
                   .arg(static_cast<double>(pos.frame) / pos.fps, 0, 'f', 2)
                   .arg(static_cast<double>(std::max<qint64>(0, toEnd)) / pos.fps, 0, 'f', 2)
                   .arg(theme::Grouped(pos.end - pos.first))
                   .arg(std::max<qsizetype>(1, _session.Branches().size()));
    }
    p.setPen(theme::kDim);
    p.drawText(QRectF(16, 0, width() / 2.0, height()), Qt::AlignVCenter | Qt::AlignLeft, left);
    QString right;
    QColor color = theme::kOk;
    if (!_session.LastError().isEmpty())
    {
        right = _session.LastError();
        color = theme::kWarn;
    }
    else if (!_connection.IsOpen())
    {
        right = _connection.LastError().isEmpty() ? QStringLiteral("connecting…")
                                                  : QStringLiteral("reconnecting: %1").arg(_connection.LastError());
        color = theme::kWarn;
    }
    else
        right = _session.Attached() ? QStringLiteral("● connected") : QStringLiteral("● connected, no instance");
    p.setPen(color);
    const QString text = p.fontMetrics().elidedText(right, Qt::ElideLeft, std::max(40, width() / 2 - 32));
    p.drawText(QRectF(width() / 2.0, 0, width() / 2.0 - 16, height()), Qt::AlignVCenter | Qt::AlignRight, text);
}

/// endregion </StatusLine>

}  // namespace studio
