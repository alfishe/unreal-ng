#include "widgets/hudoverlay.h"

#include "widgets/theme.h"

#include <QFontMetricsF>
#include <QKeyEvent>
#include <QPainter>

#include <algorithm>

namespace studio
{
namespace
{
constexpr double kRow = 26;       // one key line
constexpr double kTitle = 30;     // a group's title line
constexpr double kGroupGap = 14;  // between the groups of a column
constexpr double kPad = 28;       // inside the card
constexpr double kColumnGap = 40;
constexpr double kKeyGap = 14;    // between a keycap and its text

struct Group
{
    QString name;
    QVector<const KeyHint*> rows;
    [[nodiscard]] double Height() const
    {
        return kTitle + rows.size() * kRow;
    }
};
}  // namespace

HudOverlay::HudOverlay(QWidget* parent) : QWidget(parent)
{
    setAccessibleName(QStringLiteral("Keyboard and mouse"));
    setFocusPolicy(Qt::StrongFocus);
    hide();
    if (parent != nullptr)
    {
        parent->installEventFilter(this);
        setGeometry(parent->rect());
    }
}

QString HudOverlay::KeyText(const QKeySequence& key)
{
    QString text = key.toString(QKeySequence::NativeText);
#ifdef Q_OS_MACOS
    text.replace(QChar(0x2196), QStringLiteral("Home")).replace(QChar(0x2198), QStringLiteral("End"));
#endif
    return text;
}

void HudOverlay::SetHints(QVector<KeyHint> hints)
{
    _hints = std::move(hints);
    QStringList lines;
    for (const KeyHint& h : _hints)
        lines << QStringLiteral("%1: %2").arg(h.keys, h.what);
    setAccessibleDescription(lines.join(QStringLiteral("; ")));
    update();
}

void HudOverlay::Toggle()
{
    if (isVisible())
    {
        hide();
        if (parentWidget() != nullptr)
            parentWidget()->setFocus();
        return;
    }
    if (parentWidget() != nullptr)
        setGeometry(parentWidget()->rect());
    show();
    raise();
    setFocus();
}

bool HudOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize)
        setGeometry(parentWidget()->rect());
    return QWidget::eventFilter(watched, event);
}

bool HudOverlay::event(QEvent* event)
{
    // While the card is up its keys are its own: the window's shortcuts (Space plays, ← steps) stay quiet
    if (event->type() == QEvent::ShortcutOverride)
    {
        event->accept();
        return true;
    }
    return QWidget::event(event);
}

void HudOverlay::mousePressEvent(QMouseEvent*)
{
    Toggle();
}

void HudOverlay::keyPressEvent(QKeyEvent* event)
{
    // Every key closes the card: Esc, ? and F1 as the card says, any other one too (nothing behind it reacts while it
    // is up, so a key that seems to do nothing would be worse)
    event->accept();
    Toggle();
}

void HudOverlay::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), theme::Alpha(theme::kCanvas, theme::IsDark() ? 200 : 170));

    // The groups in the order of their first key, then split in two columns of about equal height
    QVector<Group> groups;
    for (const KeyHint& h : _hints)
    {
        auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.name == h.group; });
        if (it == groups.end())
        {
            groups.append(Group{h.group, {}});
            it = groups.end() - 1;
        }
        it->rows.append(&h);
    }
    double total = 0;
    for (const Group& g : groups)
        total += g.Height() + kGroupGap;
    QVector<Group> columns[2];
    double heights[2] = {0, 0};
    for (const Group& g : groups)
    {
        // In order: the first column takes groups while its middle stays above half the total, the rest go right
        const bool left = columns[1].isEmpty() && (heights[0] == 0 || heights[0] + g.Height() / 2 <= total / 2);
        const int c = left ? 0 : 1;
        columns[c].append(g);
        heights[c] += g.Height() + kGroupGap;
    }

    const QFont keyFont = theme::Mono(11.5, QFont::Medium);
    const QFont textFont = theme::Ui(13);
    const QFontMetricsF keyMetrics(keyFont);
    const QFontMetricsF textMetrics(textFont);
    double keyWidth[2] = {0, 0};
    double textWidth[2] = {0, 0};
    for (int c = 0; c < 2; ++c)
        for (const Group& g : columns[c])
            for (const KeyHint* h : g.rows)
            {
                keyWidth[c] = std::max(keyWidth[c], keyMetrics.horizontalAdvance(h->keys) + 16);
                textWidth[c] = std::max(textWidth[c], textMetrics.horizontalAdvance(h->what));
            }
    const double columnWidth[2] = {keyWidth[0] + kKeyGap + textWidth[0], keyWidth[1] + kKeyGap + textWidth[1]};
    const double header = 46;
    const double cardWidth = 2 * kPad + columnWidth[0] + (columns[1].isEmpty() ? 0 : kColumnGap + columnWidth[1]);
    const double cardHeight = 2 * kPad + header + std::max(heights[0], heights[1]) - kGroupGap;
    const QRectF card((width() - cardWidth) / 2, std::max(16.0, (height() - cardHeight) / 2), cardWidth, cardHeight);

    p.setPen(QPen(theme::kLine2, 1));
    p.setBrush(theme::kPanel);
    p.drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    p.setFont(theme::Ui(16, QFont::DemiBold));
    p.setPen(theme::kText);
    p.drawText(QRectF(card.left() + kPad, card.top() + kPad - 6, cardWidth, 30), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Keyboard and mouse"));
    p.setFont(theme::Ui(12));
    p.setPen(theme::kDim);
    p.drawText(QRectF(card.left(), card.top() + kPad - 6, cardWidth - kPad, 30), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("Esc closes"));

    double x = card.left() + kPad;
    for (int c = 0; c < 2; ++c)
    {
        double y = card.top() + kPad + header;
        for (const Group& g : columns[c])
        {
            p.setFont(theme::Ui(11, QFont::DemiBold));
            p.setPen(theme::kDim);
            p.drawText(QRectF(x, y, columnWidth[c], kTitle - 6), Qt::AlignLeft | Qt::AlignBottom, g.name.toUpper());
            y += kTitle;
            for (const KeyHint* h : g.rows)
            {
                p.setFont(keyFont);
                const double w = keyMetrics.horizontalAdvance(h->keys) + 16;
                const QRectF cap(x + keyWidth[c] - w, y + 2, w, kRow - 6);
                p.setPen(QPen(theme::kWellLine, 1));
                p.setBrush(theme::kWell);
                p.drawRoundedRect(cap.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
                p.setPen(theme::kText);
                p.drawText(cap, Qt::AlignCenter, h->keys);
                p.setFont(textFont);
                p.setPen(theme::kText);
                p.drawText(QRectF(x + keyWidth[c] + kKeyGap, y, textWidth[c] + 4, kRow - 2),
                           Qt::AlignLeft | Qt::AlignVCenter, h->what);
                y += kRow;
            }
            y += kGroupGap;
        }
        x += columnWidth[c] + kColumnGap;
    }
}

}  // namespace studio
