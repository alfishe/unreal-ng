#include "widgets/studiostyle.h"

#include "widgets/theme.h"

#include <QFontMetricsF>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QStyleFactory>
#include <QStyleOptionMenuItem>

#include <cmath>

namespace studio
{

namespace
{

/// The label and the shortcut of a menu item's text ("Add mark\tM")
QPair<QString, QString> Split(const QString& text)
{
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    return tab < 0 ? qMakePair(text, QString()) : qMakePair(text.left(tab), text.mid(tab + 1));
}

/// A line of text in a row, its capitals centred on the row's middle (not the font box: Inter's box sits low)
void DrawCentred(QPainter* p, const QRectF& row, qreal x, const QString& text, const QFont& font, const QColor& color,
                 bool alignRight = false)
{
    p->setFont(font);
    p->setPen(color);
    const QFontMetricsF fm(font);
    const qreal baseline = std::round(row.center().y() + fm.capHeight() / 2.0);
    const qreal left = alignRight ? x - fm.horizontalAdvance(text) : x;
    p->drawText(QPointF(left, baseline), text);
}

}  // namespace

StudioStyle::StudioStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion")))
{
}

void StudioStyle::polish(QWidget* widget)
{
    QProxyStyle::polish(widget);
    if (auto* menu = qobject_cast<QMenu*>(widget))
    {
        // The rounded panel's corners show what is behind the menu
        menu->setAttribute(Qt::WA_TranslucentBackground, true);
        menu->setWindowFlag(Qt::FramelessWindowHint, true);
        menu->setFont(theme::Ui(kTextPx));
    }
}

void StudioStyle::unpolish(QWidget* widget)
{
    if (auto* menu = qobject_cast<QMenu*>(widget))
        menu->setAttribute(Qt::WA_TranslucentBackground, false);
    QProxyStyle::unpolish(widget);
}

int StudioStyle::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const
{
    switch (metric)
    {
        case PM_MenuPanelWidth:
            return 1;
        case PM_MenuHMargin:
        case PM_MenuVMargin:
            return kMargin - 1;  // inside the 1 px border
        case PM_SubMenuOverlap:
            return -(kMargin + 2);  // a submenu's rows line up with its parent row
        case PM_MenuScrollerHeight:
            return kRowHeight / 2;
        default:
            return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

int StudioStyle::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                           QStyleHintReturn* returnData) const
{
    switch (hint)
    {
        case SH_Menu_FlashTriggeredItem:
        case SH_Menu_FadeOutOnHide:
            return 0;
        case SH_Menu_SubMenuPopupDelay:
            return 150;
        default:
            return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
}

QSize StudioStyle::sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size,
                                    const QWidget* widget) const
{
    if (type != CT_MenuItem)
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
    if (item == nullptr)
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    if (item->menuItemType == QStyleOptionMenuItem::Separator)
        return {kTextPad * 2, kSeparatorHeight};
    // A widget action (the color picker) keeps its own size
    if (item->menuItemType == QStyleOptionMenuItem::EmptyArea)
        return size;
    const auto [label, shortcut] = Split(item->text);
    const QFontMetricsF text(theme::Ui(kTextPx));
    const QFontMetricsF keys(theme::Mono(kShortcutPx));
    qreal w = kTextPad * 2 + text.horizontalAdvance(label);
    if (item->menuHasCheckableItems)
        w += kCheckColumn;
    if (!shortcut.isEmpty())
        w += kShortcutGap + keys.horizontalAdvance(shortcut);
    if (item->menuItemType == QStyleOptionMenuItem::SubMenu)
        w += kChevronColumn;
    return {static_cast<int>(std::ceil(w)), kRowHeight};
}

void StudioStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                                const QWidget* widget) const
{
    if (element == PE_PanelMenu || element == PE_FrameMenu)
    {
        if (element == PE_FrameMenu)
            return;  // the panel draws its own border
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setCompositionMode(QPainter::CompositionMode_Source);
        painter->fillRect(option->rect, Qt::transparent);
        painter->setCompositionMode(QPainter::CompositionMode_SourceOver);
        const QRectF panel = QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5);
        painter->setPen(QPen(theme::kLine2, 1));
        painter->setBrush(theme::kPanel2);
        painter->drawRoundedRect(panel, kRadius, kRadius);
        painter->restore();
        return;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void StudioStyle::drawControl(ControlElement element, const QStyleOption* option, QPainter* painter,
                              const QWidget* widget) const
{
    if (element == CE_MenuEmptyArea || element == CE_MenuTearoff)
        return;  // the panel is already painted
    if (element != CE_MenuItem)
    {
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }
    const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
    if (item == nullptr)
        return;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRectF row(option->rect);
    if (item->menuItemType == QStyleOptionMenuItem::Separator)
    {
        const qreal y = std::floor(row.center().y()) + 0.5;
        painter->setPen(QPen(theme::kLine, 1));
        painter->drawLine(QPointF(row.left() + 6, y), QPointF(row.right() - 6, y));
        painter->restore();
        return;
    }
    const bool enabled = (item->state & State_Enabled) != 0;
    const bool selected = enabled && (item->state & State_Selected) != 0;
    if (selected)
    {
        painter->setPen(Qt::NoPen);
        painter->setBrush(theme::kAccent);
        painter->drawRoundedRect(row, kRowRadius, kRowRadius);
    }
    const QColor ink = selected ? theme::kOnAccent : enabled ? theme::kText : theme::kDim2;
    const QColor dim = selected ? theme::Alpha(theme::kOnAccent, 190) : theme::kDim2;
    qreal x = row.left() + kTextPad;
    if (item->menuHasCheckableItems)
    {
        if (item->checkType != QStyleOptionMenuItem::NotCheckable && item->checked)
        {
            // A tick, drawn: the same weight in both themes and every font
            const QPointF c(x + 5, row.center().y());
            QPainterPath tick;
            tick.moveTo(c + QPointF(-4.5, 0.5));
            tick.lineTo(c + QPointF(-1.5, 3.5));
            tick.lineTo(c + QPointF(4.5, -3.5));
            painter->setPen(QPen(ink, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(Qt::NoBrush);
            painter->drawPath(tick);
        }
        x += kCheckColumn;
    }
    const auto [label, shortcut] = Split(item->text);
    QString shown = label;
    shown.remove(QLatin1Char('&'));  // no mnemonics in the studio
    DrawCentred(painter, row, x, shown, theme::Ui(kTextPx, QFont::Medium), ink);
    qreal right = row.right() - kTextPad + 1;
    if (item->menuItemType == QStyleOptionMenuItem::SubMenu)
    {
        const QPointF c(row.right() - kTextPad + 1 - 3, row.center().y());
        QPainterPath chevron;
        chevron.moveTo(c + QPointF(-2.5, -4));
        chevron.lineTo(c + QPointF(1.5, 0));
        chevron.lineTo(c + QPointF(-2.5, 4));
        painter->setPen(QPen(selected ? ink : theme::kDim, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(chevron);
        right -= kChevronColumn;
    }
    if (!shortcut.isEmpty())
        DrawCentred(painter, row, right, shortcut, theme::Mono(kShortcutPx), dim, true);
    painter->restore();
}

}  // namespace studio
