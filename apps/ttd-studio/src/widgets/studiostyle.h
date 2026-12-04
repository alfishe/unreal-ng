// The studio's style: Fusion for the stock parts (splitters, tooltips, dialogs), the menus painted like the rest of
// the studio on every platform: a rounded panel, 26 px rows, the text centred on its cap height, the shortcut in the
// mono face on the right, an accent row under the pointer, check marks and submenu chevrons drawn by hand.
#pragma once

#include <QProxyStyle>

namespace studio
{

class StudioStyle : public QProxyStyle
{
    Q_OBJECT

public:
    StudioStyle();

    static constexpr int kRowHeight = 26;
    static constexpr int kSeparatorHeight = 9;
    static constexpr int kRadius = 8;     // the panel
    static constexpr int kRowRadius = 5;  // the row under the pointer
    static constexpr int kMargin = 5;     // panel edge to the rows, every side
    static constexpr int kTextPad = 12;   // row edge to the text
    static constexpr int kCheckColumn = 20;
    static constexpr int kShortcutGap = 28;
    static constexpr int kChevronColumn = 16;
    static constexpr qreal kTextPx = 13;
    static constexpr qreal kShortcutPx = 12;

    void polish(QWidget* widget) override;
    void unpolish(QWidget* widget) override;
    int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr,
                    const QWidget* widget = nullptr) const override;
    int styleHint(StyleHint hint, const QStyleOption* option = nullptr, const QWidget* widget = nullptr,
                  QStyleHintReturn* returnData = nullptr) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size,
                           const QWidget* widget) const override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                       const QWidget* widget = nullptr) const override;
    void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget = nullptr) const override;
};

}  // namespace studio
