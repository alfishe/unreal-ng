#include "widgets/palettepicker.h"

#include "widgets/theme.h"

#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QWidgetAction>

namespace studio
{

namespace
{
constexpr int kRows = theme::kTagColors / theme::kTagColumns;
constexpr int kNoneHeight = 24;
}  // namespace

PalettePicker::PalettePicker(int current, QWidget* parent)
    : QWidget(parent)
    , _current(current)
{
    setMouseTracking(true);
    setAttribute(Qt::WA_Hover);
}

void PalettePicker::AddTo(QMenu* menu, int current, const std::function<void(int)>& picked)
{
    auto* action = new QWidgetAction(menu);
    auto* picker = new PalettePicker(current, menu);
    action->setDefaultWidget(picker);
    menu->addAction(action);
    QObject::connect(picker, &PalettePicker::picked, menu, [menu, picked](int index) {
        picked(index);
        menu->close();
    });
}

QSize PalettePicker::sizeHint() const
{
    const int w = kPad * 2 + theme::kTagColumns * kSwatch + (theme::kTagColumns - 1) * kGap;
    const int h = kPad * 2 + kNoneHeight + kGap + kRows * kSwatch + (kRows - 1) * kGap;
    return {w, h};
}

QRectF PalettePicker::NoneRect() const
{
    return QRectF(kPad, kPad, width() - kPad * 2, kNoneHeight);
}

QRectF PalettePicker::CellRect(int index) const
{
    const int row = index / theme::kTagColumns;
    const int column = index % theme::kTagColumns;
    return QRectF(kPad + column * (kSwatch + kGap), kPad + kNoneHeight + kGap + row * (kSwatch + kGap), kSwatch,
                  kSwatch);
}

int PalettePicker::CellAt(const QPointF& at) const
{
    if (NoneRect().contains(at))
        return -1;
    for (int i = 0; i < theme::kTagColors; ++i)
        if (CellRect(i).adjusted(-kGap / 2.0, -kGap / 2.0, kGap / 2.0, kGap / 2.0).contains(at))
            return i;
    return -2;
}

void PalettePicker::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    // "No color": a row with a struck swatch and its name
    const QRectF none = NoneRect();
    if (_hover == -1 || _current < 0)
    {
        p.setPen(Qt::NoPen);
        p.setBrush(_hover == -1 ? theme::kButtonHover : theme::Alpha(theme::kSelection, 120));
        p.drawRoundedRect(none, 5, 5);
    }
    const QRectF chip(none.left() + 4, none.center().y() - 7, 14, 14);
    p.setPen(QPen(theme::kDim, 1.2));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(chip, 3, 3);
    p.drawLine(chip.bottomLeft() + QPointF(2, -2), chip.topRight() + QPointF(-2, 2));
    p.setFont(theme::Ui(12));
    p.setPen(theme::kText);
    p.drawText(none.adjusted(26, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("No color"));

    for (int i = 0; i < theme::kTagColors; ++i)
    {
        const QRectF cell = CellRect(i);
        const QColor color = theme::TagColor(i);
        p.setPen(QPen(theme::Alpha(theme::kLine2, 160), 1));
        p.setBrush(color);
        p.drawRoundedRect(cell.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        if (i == _hover || i == _current)
        {
            // A ring in the canvas color then the text color: it shows on light and dark swatches alike
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(theme::kText, 1.6));
            p.drawRoundedRect(cell.adjusted(-2.5, -2.5, 2.5, 2.5), 6, 6);
        }
        if (i == _current)
        {
            // A check, black or white by the swatch's lightness
            p.setPen(QPen(color.lightnessF() > 0.6 ? QColor(20, 20, 20) : QColor(255, 255, 255), 2, Qt::SolidLine,
                          Qt::RoundCap, Qt::RoundJoin));
            const QPointF c = cell.center();
            p.drawPolyline(QVector<QPointF>{c + QPointF(-4.5, 0.5), c + QPointF(-1.5, 3.5), c + QPointF(4.5, -3.5)});
        }
    }
}

void PalettePicker::mouseMoveEvent(QMouseEvent* event)
{
    const int cell = CellAt(event->position());
    if (cell != _hover)
    {
        _hover = cell;
        setToolTip(cell >= -1 ? theme::TagColorName(cell) : QString());
        update();
    }
}

void PalettePicker::mouseReleaseEvent(QMouseEvent* event)
{
    const int cell = CellAt(event->position());
    if (event->button() == Qt::LeftButton && cell >= -1)
        emit picked(cell);
}

void PalettePicker::leaveEvent(QEvent*)
{
    _hover = -2;
    update();
}

}  // namespace studio
