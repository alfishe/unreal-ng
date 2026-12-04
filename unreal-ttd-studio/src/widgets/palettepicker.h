// The standard color control of the studio: the tag palette's 32 swatches in an 8 x 4 grid and a "no color" cell,
// painted like the rest of the studio (one look on every platform). Marks use it now, branches and tags later.
// In a menu it sits in a QWidgetAction (PalettePicker::AddTo): a pick closes the menu.
#pragma once

#include <QWidget>

#include <functional>

class QMenu;

namespace studio
{

class PalettePicker : public QWidget
{
    Q_OBJECT

public:
    /// @p current: the selected index (-1 none)
    explicit PalettePicker(int current, QWidget* parent = nullptr);

    /// Adds the picker to the menu; @p picked gets the index (-1: no color) and the menu closes
    static void AddTo(QMenu* menu, int current, const std::function<void(int)>& picked);

    [[nodiscard]] QSize sizeHint() const override;

    static constexpr int kSwatch = 20;
    static constexpr int kGap = 4;
    static constexpr int kPad = 8;

signals:
    void picked(int index);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    /// The cell under the point: 0..31 a swatch, -1 the "no color" cell, -2 nothing
    [[nodiscard]] int CellAt(const QPointF& at) const;
    [[nodiscard]] QRectF CellRect(int index) const;
    [[nodiscard]] QRectF NoneRect() const;

    int _current = -1;
    int _hover = -2;
};

}  // namespace studio
