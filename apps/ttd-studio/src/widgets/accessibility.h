// Accessibility of the painted widgets. The studio draws its controls with QPainter (the transport buttons, the speed
// bar, the theme switch): no child widget stands behind them, so a screen reader would see one blank widget. A widget
// that paints controls lists them (PaintedControls); a QAccessible factory shows each as a child element with its
// name, role, state and place, and a press action that does what a click does.
#pragma once

#include <QAccessible>
#include <QRect>
#include <QString>
#include <QVector>

#include <functional>

namespace studio
{

struct PaintedControl
{
    QString name;
    QAccessible::Role role = QAccessible::Button;
    QRect rect;           // in the widget's coordinates
    bool enabled = true;
    bool checkable = false;
    bool checked = false;
    QString value;        // a slider's or a readout's value as text ("4x")
    QString keys;         // the shortcut, for the screen reader
    std::function<void()> press;  // empty: nothing to press (a readout)
};

class PaintedControls
{
public:
    virtual ~PaintedControls() = default;
    /// The controls as they stand now (the list keeps its length; names, states and places may change)
    [[nodiscard]] virtual QVector<PaintedControl> AccessibleControls() const = 0;
};

/// Registers the factory (once, before the first window)
void InstallAccessibility();

}  // namespace studio
