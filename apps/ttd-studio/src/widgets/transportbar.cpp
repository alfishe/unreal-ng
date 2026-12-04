#include "widgets/transportbar.h"

#include "model/session.h"
#include "widgets/theme.h"
#include "widgets/timelineview.h"

#include <QFontMetricsF>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace studio
{
namespace
{
constexpr double kHeight = 64;
constexpr double kReadout = 310;   // the timecode and the frame / t-state line on the left
constexpr double kRecWidth = 128;  // the record button: the icon and one word of what a press records
constexpr double kButton = 38;
constexpr double kPlay = 46;
constexpr double kPillPad = 5;
constexpr double kDialWidth = 360;
constexpr int kSpeedCount = static_cast<int>(std::size(TransportBar::kSpeeds));
}  // namespace

TransportBar::TransportBar(Session& session, TimelineView& timeline, QWidget* parent)
    : QWidget(parent), _session(session), _timeline(timeline)
{
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    auto attached = [this] { return _session.Attached() && _session.GetPosition().valid; };
    auto history = [this] { return _session.Attached() && _session.GetPosition().valid && _session.GetPosition().history; };
    auto add = [this](QString id, QString icon, QString tip, Kind kind, std::function<void()> action,
                      std::function<bool()> enabled, std::function<bool()> on = {}) {
        _buttons.append(Button{std::move(id), std::move(icon), std::move(tip), kind, {}, std::move(action),
                               std::move(enabled), std::move(on)});
    };
    add("start", "to-start", "To the first frame (Home)", Kind::Plain, [this] { _session.ToStart(); }, history);
    add("back", "step-back", "Step back one frame (←)", Kind::Plain, [this] { _session.Step(-1); }, history);
    add("reverse", "reverse", "Play backward (J)", Kind::Plain,
        [this] { _session.SetSpeed(_session.Speed() < 0 ? 0 : -1); }, history,
        [this] { return _session.Speed() < 0; });
    add("play", "play", "Play / pause (Space)", Kind::Play, [this] { _session.TogglePlay(); }, attached);
    add("fwd", "step-fwd", "Step forward one frame (→)", Kind::Plain, [this] { _session.Step(1); }, history);
    add("end", "to-end", "To the last frame (End)", Kind::Plain, [this] { _session.ToEnd(); }, history);
    add("rec", "record", "Record from here (R): in the past a new branch forks at the cursor, at the end the branch "
        "continues; with no recording one starts",
        Kind::Record, [this] { _session.Record(); }, [this, attached] { return attached() && !_session.Recording(); },
        [this] { return _session.Recording(); });
    add("follow", "follow", "Follow the playhead", Kind::Toggle, [this] { _timeline.SetFollow(!_timeline.Follow()); },
        attached, [this] { return _timeline.Follow(); });
    add("fit", "zoom-fit", "Fit the history (F): lit while the whole history is in view", Kind::Toggle,
        [this] { _timeline.FitAll(); }, history, [this] { return _timeline.Fitted(); });

    connect(&_session, &Session::changed, this, [this](unsigned changes) {
        if (changes & (Session::kPositionChange | Session::kSpeedChange | Session::kRunStateChange | Session::kAttachedChange))
            update();
    });
    connect(&_timeline, &TimelineView::viewChanged, this, qOverload<>(&QWidget::update));
}

QSize TransportBar::sizeHint() const
{
    return {1200, static_cast<int>(kHeight)};
}

QSize TransportBar::minimumSizeHint() const
{
    return {900, static_cast<int>(kHeight)};
}

void TransportBar::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    Layout();
}

void TransportBar::Layout()
{
    _pills.clear();
    const double cy = kHeight / 2;
    // Transport pill centered at ~36 % of the width (the readout takes the left)
    const double transportWidth = 5 * kButton + kPlay + 2 * kPillPad + 6 * 2 + 16;
    double x = std::max(kReadout, width() * 0.36 - transportWidth / 2);
    const QRectF transport(x, cy - (kPlay + 2 * kPillPad) / 2 + 2, transportWidth, kButton + 2 * kPillPad);
    _pills.append(QRectF(transport.left(), cy - (kButton + 2 * kPillPad) / 2, transportWidth, kButton + 2 * kPillPad));
    double bx = transport.left() + kPillPad;
    for (Button& b : _buttons)
    {
        if (b.id == "rec")
            break;
        if (b.kind == Kind::Play)
        {
            bx += 6;
            b.rect = QRectF(bx, cy - kPlay / 2, kPlay, kPlay);
            bx += kPlay + 6;
        }
        else
        {
            if (b.id == "back" || b.id == "end")
                bx += 8;  // groups: |to start| step back, reverse, PLAY, step fwd |to end|
            b.rect = QRectF(bx, cy - kButton / 2, kButton, kButton);
            bx += kButton + 2;
        }
    }
    x = _pills.last().right() + 14;
    for (Button& b : _buttons)
        if (b.id == "rec")
        {
            _pills.append(QRectF(x, cy - (kButton + 2 * kPillPad) / 2, kRecWidth + 2 * kPillPad, kButton + 2 * kPillPad));
            b.rect = QRectF(x + kPillPad, cy - kButton / 2, kRecWidth, kButton);
            x += kRecWidth + 2 * kPillPad + 14;
        }
    const double togglesWidth = 2 * kButton + 2 + 2 * kPillPad;
    _pills.append(QRectF(x, cy - (kButton + 2 * kPillPad) / 2, togglesWidth, kButton + 2 * kPillPad));
    double tx = x + kPillPad;
    for (Button& b : _buttons)
        if (b.kind == Kind::Toggle)
        {
            b.rect = QRectF(tx, cy - kButton / 2, kButton, kButton);
            tx += kButton + 2;
        }
    const double dialLeft = std::max(x + togglesWidth + 40, width() - kDialWidth - 190.0);
    _dial = QRectF(dialLeft, cy - 14, std::min(kDialWidth, width() - dialLeft - 170.0), 26);
}

QVector<PaintedControl> TransportBar::AccessibleControls() const
{
    QVector<PaintedControl> controls;
    const Position& pos = _session.GetPosition();
    PaintedControl readout;
    readout.name = QStringLiteral("Position");
    readout.role = QAccessible::StaticText;
    readout.rect = QRect(0, 0, static_cast<int>(kReadout), height());
    if (pos.valid)
        readout.value = QStringLiteral("%1, frame %2").arg(theme::Time(pos.frame, pos.fps)).arg(pos.frame);
    controls.append(readout);
    // A button's tip is "What it does (Key): more": the name and the key for the screen reader
    static const QRegularExpression kTip(QStringLiteral("^([^(:]*?)\\s*(?:\\(([^)]*)\\))?(?::.*)?$"));
    for (const Button& b : _buttons)
    {
        PaintedControl c;
        const QRegularExpressionMatch m = kTip.match(b.tip);
        c.name = m.hasMatch() ? m.captured(1) : b.tip;
        c.keys = m.hasMatch() ? m.captured(2) : QString();
        if (b.kind == Kind::Play)
            c.name = IconOf(b) == QLatin1String("pause") ? QStringLiteral("Pause") : QStringLiteral("Play");
        c.rect = b.rect.toAlignedRect();
        c.enabled = !b.enabled || b.enabled();
        c.checkable = b.kind == Kind::Toggle || b.kind == Kind::Record || b.id == QLatin1String("reverse");
        c.checked = b.on && b.on();
        c.press = b.action;
        controls.append(std::move(c));
    }
    PaintedControl speed;
    speed.name = QStringLiteral("Shuttle speed");
    speed.role = QAccessible::Slider;
    speed.rect = _dial.toAlignedRect();
    speed.enabled = pos.valid && pos.history;
    speed.value = _session.Speed() == 0 ? QStringLiteral("stopped") : QStringLiteral("%1x").arg(_session.Speed());
    speed.keys = QStringLiteral("J, K, L");
    controls.append(speed);
    return controls;
}

QString TransportBar::IconOf(const Button& b) const
{
    if (b.kind == Kind::Play && (_session.Speed() > 0 || _session.Playing() || _session.MachineRunning()))
        return QStringLiteral("pause");
    return b.icon;
}

void TransportBar::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::kPanel);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, 0.5), QPointF(width(), 0.5));
    p.drawLine(QPointF(0, height() - 0.5), QPointF(width(), height() - 0.5));

    const Position& pos = _session.GetPosition();
    // Readout: m:ss and the milliseconds (accent; they step by one frame), the frame rate it counts in, then
    // the absolute frame and the t-state within it, only a step smaller. Every field has a fixed width (sized for
    // 99 hours, 99 999 999 frames, +999 999 t-states): nothing moves while the numbers run
    const QFont timeFont = theme::Mono(26, QFont::Medium);
    // The readout (the timecode over the frame / t-state plates) sits in the bar's middle: the timecode's digits
    // from 7 px, the plates' bottom 7 px over the bar's bottom (kHeight 64)
    const double timeBase = 25;
    p.setFont(timeFont);
    // The plates' geometry (drawn below), measured here: the rate tag's right edge is the t-state plate's
    constexpr double kFieldFont = 14;
    constexpr double kFieldsLeft = 24;
    constexpr double kFieldGap = 20;
    const QFont captionFont = theme::Ui(kFieldFont, QFont::Medium);
    const QFontMetricsF caption(captionFont);
    const QFontMetricsF metrics(theme::Mono(kFieldFont));
    const QString widestFrame = theme::Grouped(99999999);
    const QString widestT = QStringLiteral("+%1").arg(theme::Grouped(999999));
    const double tValueRight = kFieldsLeft + caption.horizontalAdvance(QStringLiteral("frame")) + 6 +
                               metrics.horizontalAdvance(widestFrame) + kFieldGap +
                               caption.horizontalAdvance(QStringLiteral("t-state")) + 6 +
                               metrics.horizontalAdvance(widestT);
    if (pos.valid)
    {
        const QString full = theme::Time(pos.frame, pos.fps);
        const qsizetype cut = full.lastIndexOf(QLatin1Char('.'));
        const QString seconds = full.left(cut);
        const QString frames = full.mid(cut);
        p.setPen(theme::kText);
        p.drawText(QPointF(18, timeBase), seconds);
        p.setPen(theme::kAccent);
        p.drawText(QPointF(18 + p.fontMetrics().horizontalAdvance(seconds), timeBase), frames);
        // The rate tag: what one step of ff is
        p.setFont(theme::Mono(10.5, QFont::Medium));
        const QString rate = std::abs(pos.fps - std::round(pos.fps)) < 0.005
                                 ? QStringLiteral("%1 fps").arg(std::lround(pos.fps))
                                 : QStringLiteral("%1 fps").arg(pos.fps, 0, 'f', 2);
        const double tagWidth = p.fontMetrics().horizontalAdvance(rate) + 10;
        // Its right edge on the t-state plate's (the plate reaches 6.5 px past the value; the tag's border is drawn
        // half a pixel inside its rect)
        const double tagRight = tValueRight + 7;
        const QRectF tag(tagRight - tagWidth, timeBase - 17, tagWidth, 17);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(theme::Alpha(theme::kAccent, 140), 1));
        p.setBrush(theme::Alpha(theme::kAccent, 24));
        p.drawRoundedRect(tag.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(theme::kAccent);
        p.drawText(tag, Qt::AlignCenter, rate);
    }
    else
    {
        p.setPen(theme::kDim2);
        p.drawText(QPointF(18, timeBase), QStringLiteral("--:--:--.---"));
    }
    // The frame / t-state plates: caption and value in one size, on one baseline
    p.setFont(theme::Mono(kFieldFont));
    const double lineBase = 50;
    if (pos.valid)
    {
        double lx = kFieldsLeft;
        // A caption, then its number right-aligned in a field as wide as the widest value: the next caption never moves
        auto field = [&](const QString& name, const QString& text, const QString& widest, const QColor& color) {
            // A faint plate under the caption and its field: what the number belongs to
            const double plateWidth = caption.horizontalAdvance(name) + 6 + metrics.horizontalAdvance(widest);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(QPen(theme::kWellLine, 1));
            p.setBrush(theme::kWell);
            const QRectF plate(lx - 6.5, lineBase - 16.5, plateWidth + 13, 22);
            p.drawRoundedRect(plate, 5, 5);
            p.setRenderHint(QPainter::Antialiasing, false);
            // One baseline for both, the digits centered on the plate
            const double baseline = std::round(plate.center().y() + metrics.capHeight() / 2);
            p.setFont(captionFont);
            p.setPen(theme::kDim);
            p.drawText(QPointF(lx, baseline), name);
            lx += caption.horizontalAdvance(name) + 6;
            p.setFont(theme::Mono(kFieldFont));
            p.setPen(color);
            // The value against the field's right edge: digits line up from the right as the number grows
            p.drawText(QPointF(lx + metrics.horizontalAdvance(widest) - metrics.horizontalAdvance(text), baseline), text);
            lx += metrics.horizontalAdvance(widest);
        };
        field(QStringLiteral("frame"), theme::Grouped(pos.frame), widestFrame, theme::kText);
        lx += kFieldGap;
        // While the machine runs or the shuttle plays, the cursor sits on a frame boundary plus the last instruction's
        // overrun (0..20 t), a new one each update: noise, not a position. The t-state means something only at rest
        if (_session.Playing() || _session.MachineRunning() || _session.Speed() != 0)
            field(QStringLiteral("t-state"), QStringLiteral("—"), widestT, theme::kDim2);
        else
            field(QStringLiteral("t-state"), QStringLiteral("+%1").arg(theme::Grouped(pos.tinframe)), widestT,
                  pos.tinframe > 0 ? theme::kText : theme::kDim);
    }
    else
    {
        p.setPen(theme::kDim2);
        p.drawText(QPointF(18, lineBase), QStringLiteral("no history"));
    }

    // Pills
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const QRectF& pill : _pills)
    {
        p.setPen(QPen(theme::kWellLine, 1));
        p.setBrush(theme::kWell);
        p.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);
    }
    // Group separators in the transport pill
    p.setPen(QPen(theme::kLine2, 1));
    for (const Button& b : _buttons)
        if (b.id == "back" || b.id == "end")
            p.drawLine(QPointF(b.rect.left() - 5.5, b.rect.top() + 9), QPointF(b.rect.left() - 5.5, b.rect.bottom() - 9));

    for (int i = 0; i < _buttons.size(); ++i)
    {
        const Button& b = _buttons[i];
        const bool enabled = !b.enabled || b.enabled();
        const bool on = b.on && b.on();
        const bool hover = enabled && i == _hover;
        const bool pressed = enabled && i == _pressed;
        if (b.kind == Kind::Play)
        {
            QRadialGradient fill(b.rect.center() - QPointF(0, b.rect.height() * 0.2), b.rect.width() * 0.7);
            const QColor top = enabled ? theme::kAccentTop : theme::kOffFill;
            const QColor bottom = enabled ? theme::kAccent.darker(pressed ? 125 : 108) : theme::kOffFill2;
            fill.setColorAt(0, hover ? top.lighter(106) : top);
            fill.setColorAt(1, bottom);
            p.setPen(Qt::NoPen);
            if (enabled)
            {
                p.setBrush(theme::Alpha(theme::kAccent, 40));
                p.drawEllipse(b.rect.adjusted(-4, -4, 4, 4));
            }
            p.setBrush(fill);
            p.drawEllipse(b.rect);
            theme::DrawIcon(p, IconOf(b), b.rect, 22, enabled ? theme::kOnAccent : theme::kDim2);
            continue;
        }
        if (on || hover || pressed)
        {
            p.setPen(Qt::NoPen);
            QColor back = pressed ? theme::kButtonHover.lighter(115) : theme::kButtonHover;
            if (on && b.kind == Kind::Toggle)
                back = theme::Alpha(theme::kAccent, hover ? 46 : 32);
            if (on && b.kind == Kind::Record)
                back = theme::Alpha(theme::kRecord, 40);
            p.setBrush(back);
            p.drawRoundedRect(b.rect, 8, 8);
        }
        QColor color = enabled ? theme::kIcon : theme::kIconOff;
        if (b.kind == Kind::Record)
        {
            PaintRecord(p, b, enabled, on);
            continue;
        }
        else if (on)
            color = theme::kAccent;
        else if (hover)
            color = theme::kText;
        theme::DrawIcon(p, IconOf(b), b.rect, b.kind == Kind::Record ? 20 : 18, color);
    }

    // Shuttle speed bar
    if (_dial.width() > 120)
    {
        const double y = _dial.top() + 8;
        const QRectF track(_dial.left(), y - 4, _dial.width(), 8);
        p.setPen(QPen(theme::kWellLine, 1));
        p.setBrush(theme::kWell);
        p.drawRoundedRect(track, 4, 4);
        const int rate = _session.Rate();
        int index = kCenter;
        for (int i = 0; i < kSpeedCount; ++i)
            if (kSpeeds[i] == rate)
                index = i;
        const bool playing = _session.Speed() != 0 || _session.Playing() || _session.MachineRunning();
        const double centerX = SpeedX(kCenter);
        const double knobX = SpeedX(index);
        if (index != kCenter)
        {
            p.setPen(Qt::NoPen);
            p.setBrush(theme::Alpha(theme::kAccent, playing ? 110 : 60));
            p.drawRoundedRect(QRectF(std::min(centerX, knobX), y - 2, std::abs(knobX - centerX), 4), 2, 2);
        }
        p.setFont(theme::Mono(10));
        for (int i = 0; i < kSpeedCount; ++i)
        {
            const double x = SpeedX(i);
            const bool center = i == kCenter;
            p.setPen(QPen(center ? theme::kDim : theme::kLine2, 1));
            p.drawLine(QPointF(x, y - (center ? 6 : 2)), QPointF(x, y + (center ? 6 : 2)));
            p.setPen(i == index ? theme::kAccent : theme::kDim2);
            p.drawText(QRectF(x - 20, y + 7, 40, 14), Qt::AlignCenter, QStringLiteral("%1×").arg(kSpeeds[i]));
        }
        // The knob: filled while playing at the rate, a ring while stopped (the rate play will go at)
        if (!playing)
        {
            p.setPen(QPen(theme::kAccent, 2));
            p.setBrush(theme::kPanel);
            p.drawEllipse(QPointF(knobX, y), 6, 6);
            p.setRenderHint(QPainter::Antialiasing, false);
        }
        else
        {
        p.setPen(QPen(theme::kOnAccent, 2));
        p.setBrush(theme::kAccent);
        p.drawEllipse(QPointF(knobX, y), 7, 7);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::kOnAccent);
        p.drawEllipse(QPointF(knobX, y), 2.2, 2.2);
        }
    }
    p.setRenderHint(QPainter::Antialiasing, false);

    // Right: the shuttle and the machine
    p.setFont(theme::Mono(11));
    p.setPen(theme::kDim);
    const QString speedText = _session.MachineRunning()
                                  ? QStringLiteral("machine running")
                                  : (_session.Speed() == 0 ? QStringLiteral("stopped")
                                                           : QStringLiteral("shuttle %1×").arg(_session.Speed()));
    p.drawText(QRectF(width() - 170, 12, 154, 18), Qt::AlignRight | Qt::AlignVCenter, speedText);
    p.setPen(theme::kDim2);
    p.drawText(QRectF(width() - 170, 32, 154, 18), Qt::AlignRight | Qt::AlignVCenter,
               pos.valid ? QStringLiteral("%1 fps").arg(pos.fps, 0, 'f', 2) : QString());
}

QString TransportBar::RecordWord() const
{
    // What a press records into: the same press forks, continues or starts
    const Position& pos = _session.GetPosition();
    if (_session.Recording())
        return QStringLiteral("Recording");
    if (pos.valid && pos.state == QLatin1String("detached"))
        return pos.frame < pos.end ? QStringLiteral("New branch") : QStringLiteral("Continue");
    return QStringLiteral("Start");
}

QString TransportBar::RecordTip() const
{
    const Position& pos = _session.GetPosition();
    const QString branch = pos.branchName.isEmpty() ? QStringLiteral("the branch") : pos.branchName;
    if (_session.Recording())
        return QStringLiteral("Recording into %1").arg(branch);
    if (pos.valid && pos.state == QLatin1String("detached"))
        return pos.frame < pos.end ? QStringLiteral("Record from here (R): a new branch forks at F %1").arg(pos.frame)
                                   : QStringLiteral("Record from here (R): %1 continues").arg(branch);
    return QStringLiteral("Record (R): starts a recording");
}

void TransportBar::PaintRecord(QPainter& p, const Button& b, bool enabled, bool on) const
{
    const bool hover = enabled && _hover >= 0 && &_buttons[_hover] == &b;
    const bool pressed = enabled && _pressed >= 0 && &_buttons[_pressed] == &b;
    p.setRenderHint(QPainter::Antialiasing, true);
    if (on || hover || pressed)
    {
        p.setPen(Qt::NoPen);
        p.setBrush(on ? theme::Alpha(theme::kRecord, 40) : (pressed ? theme::kButtonHover.lighter(115) : theme::kButtonHover));
        p.drawRoundedRect(b.rect, 8, 8);
    }
    const QColor ink = enabled || on ? theme::kRecord : theme::kRecordOff;
    const QRectF icon(b.rect.left() + 2, b.rect.top(), b.rect.height() - 6, b.rect.height());
    theme::DrawIcon(p, b.icon, icon, 20, ink);
    p.setFont(theme::Ui(12.5, QFont::Medium));
    p.setPen(on ? theme::kRecord : (enabled ? theme::kIcon : theme::kIconOff));
    p.drawText(QRectF(icon.right() + 2, b.rect.top(), b.rect.right() - icon.right() - 10, b.rect.height()),
               Qt::AlignVCenter | Qt::AlignLeft, RecordWord());
}

int TransportBar::ButtonAt(const QPointF& at) const
{
    for (int i = 0; i < _buttons.size(); ++i)
        if (_buttons[i].rect.contains(at))
            return i;
    return -1;
}

double TransportBar::SpeedX(int index) const
{
    // 1x in the middle; the reverse rates share the left half, the faster ones the right half
    const double half = _dial.width() / 2;
    const double center = _dial.left() + half;
    if (index <= kCenter)
        return center - (kCenter - index) * half / kCenter;
    return center + (index - kCenter) * half / (kSpeedCount - 1 - kCenter);
}

void TransportBar::SpeedAt(double x)
{
    int best = kCenter;
    for (int i = 0; i < kSpeedCount; ++i)
        if (std::abs(SpeedX(i) - x) < std::abs(SpeedX(best) - x))
            best = i;
    _session.SetSpeed(kSpeeds[best]);
}

void TransportBar::mouseMoveEvent(QMouseEvent* event)
{
    if (_dialDrag)
    {
        SpeedAt(event->position().x());
        return;
    }
    const int hover = ButtonAt(event->position());
    if (hover != _hover)
    {
        _hover = hover;
        update();
    }
}

void TransportBar::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    if (_dial.adjusted(-10, -6, 10, 6).contains(event->position()) && _session.GetPosition().history)
    {
        _dialDrag = true;
        SpeedAt(event->position().x());
        return;
    }
    _pressed = ButtonAt(event->position());
    update();
}

void TransportBar::mouseReleaseEvent(QMouseEvent* event)
{
    _dialDrag = false;
    const int released = ButtonAt(event->position());
    if (released >= 0 && released == _pressed)
    {
        const Button& b = _buttons[released];
        if ((!b.enabled || b.enabled()) && b.action)
            b.action();
    }
    _pressed = -1;
    update();
}

void TransportBar::leaveEvent(QEvent*)
{
    _hover = -1;
    update();
}

bool TransportBar::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip)
    {
        auto* help = static_cast<QHelpEvent*>(event);
        const int i = ButtonAt(help->pos());
        if (i >= 0)
            QToolTip::showText(help->globalPos(), _buttons[i].kind == Kind::Record ? RecordTip() : _buttons[i].tip, this,
                               _buttons[i].rect.toRect());
        else if (_dial.adjusted(-10, -6, 10, 6).contains(help->pos()))
            QToolTip::showText(help->globalPos(), QStringLiteral("Shuttle speed: J / K / L"), this);
        else
            QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

}  // namespace studio
