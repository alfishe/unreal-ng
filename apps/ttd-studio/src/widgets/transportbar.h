// The transport row under the monitors, painted as one widget: the time readout, the transport (to start, step back,
// play backward, play / pause, step forward, to end), record, the view toggles (follow, fit) and the shuttle speed
// bar (-16x .. 16x, 0 in the middle stops).
#pragma once

#include "widgets/accessibility.h"

#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>

class QPainter;

namespace studio
{

class Session;
class TimelineView;

class TransportBar : public QWidget, public PaintedControls
{
    Q_OBJECT

public:
    TransportBar(Session& session, TimelineView& timeline, QWidget* parent = nullptr);

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;
    /// The readout, the buttons and the speed bar for a screen reader
    [[nodiscard]] QVector<PaintedControl> AccessibleControls() const override;

    /// The shuttle's rates: 1x in the middle (the default), reverse to its left, faster to its right; stopping is
    /// the play button's (or K), not a point on the scale
    static constexpr int kSpeeds[] = {-16, -8, -4, -2, -1, 1, 2, 4, 8, 16};
    static constexpr int kCenter = 5;  // 1x

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool event(QEvent* event) override;

private:
    enum class Kind
    {
        Plain,
        Play,
        Record,
        Toggle,
    };
    struct Button
    {
        QString id;
        QString icon;
        QString tip;
        Kind kind = Kind::Plain;
        QRectF rect;
        std::function<void()> action;
        std::function<bool()> enabled;
        std::function<bool()> on;
    };

    void Layout();
    int ButtonAt(const QPointF& at) const;
    [[nodiscard]] double SpeedX(int index) const;
    void SpeedAt(double x);
    [[nodiscard]] QString IconOf(const Button& b) const;
    void PaintRecord(QPainter& p, const Button& b, bool enabled, bool on) const;
    [[nodiscard]] QString RecordWord() const;
    [[nodiscard]] QString RecordTip() const;

    Session& _session;
    TimelineView& _timeline;
    QVector<Button> _buttons;
    QVector<QRectF> _pills;
    QRectF _dial;
    int _hover = -1;
    int _pressed = -1;
    bool _dialDrag = false;
};

}  // namespace studio
