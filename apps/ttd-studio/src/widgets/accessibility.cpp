#include "widgets/accessibility.h"

#include <QAccessibleWidget>
#include <QWidget>

#include <map>

namespace studio
{
namespace
{

class PaintedWidgetAccessible;

/// One painted control: asks its widget for the current list every time, so it never holds stale state
class PaintedChildAccessible : public QAccessibleInterface, public QAccessibleActionInterface
{
public:
    PaintedChildAccessible(PaintedWidgetAccessible* parent, int index) : _parent(parent), _index(index)
    {
    }

    [[nodiscard]] bool isValid() const override;
    [[nodiscard]] QObject* object() const override
    {
        return nullptr;
    }
    [[nodiscard]] QWindow* window() const override;
    [[nodiscard]] QAccessibleInterface* parent() const override;
    [[nodiscard]] QAccessibleInterface* child(int) const override
    {
        return nullptr;
    }
    [[nodiscard]] int childCount() const override
    {
        return 0;
    }
    [[nodiscard]] int indexOfChild(const QAccessibleInterface*) const override
    {
        return -1;
    }
    [[nodiscard]] QAccessibleInterface* childAt(int, int) const override
    {
        return nullptr;
    }
    [[nodiscard]] QAccessibleInterface* focusChild() const override
    {
        return nullptr;
    }
    [[nodiscard]] QString text(QAccessible::Text t) const override
    {
        const PaintedControl c = Control();
        switch (t)
        {
            case QAccessible::Name:
                return c.name;
            case QAccessible::Value:
                return c.value;
            case QAccessible::Accelerator:
                return c.keys;
            default:
                return {};
        }
    }
    void setText(QAccessible::Text, const QString&) override
    {
    }
    [[nodiscard]] QRect rect() const override;
    [[nodiscard]] QAccessible::Role role() const override
    {
        return Control().role;
    }
    [[nodiscard]] QAccessible::State state() const override
    {
        const PaintedControl c = Control();
        QAccessible::State s;
        s.disabled = !c.enabled;
        s.checkable = c.checkable;
        s.checked = c.checked;
        s.pressed = c.checked && c.role == QAccessible::Button;
        return s;
    }
    void* interface_cast(QAccessible::InterfaceType type) override
    {
        return type == QAccessible::ActionInterface ? static_cast<QAccessibleActionInterface*>(this) : nullptr;
    }

    [[nodiscard]] QStringList actionNames() const override
    {
        const PaintedControl c = Control();
        if (!c.press || !c.enabled)
            return {};
        return {c.checkable ? toggleAction() : pressAction()};
    }
    void doAction(const QString& name) override
    {
        const PaintedControl c = Control();
        if (c.press && c.enabled && (name == pressAction() || name == toggleAction()))
            c.press();
    }
    [[nodiscard]] QStringList keyBindingsForAction(const QString&) const override
    {
        const QString keys = Control().keys;
        return keys.isEmpty() ? QStringList{} : QStringList{keys};
    }

private:
    [[nodiscard]] PaintedControl Control() const;

    PaintedWidgetAccessible* _parent;
    int _index;
};

/// A widget that paints controls: the stock widget interface plus one child per control
class PaintedWidgetAccessible : public QAccessibleWidget
{
public:
    PaintedWidgetAccessible(QWidget* widget, const PaintedControls* controls)
        : QAccessibleWidget(widget, QAccessible::Grouping), _controls(controls)
    {
    }
    ~PaintedWidgetAccessible() override
    {
        for (const auto& [index, id] : _children)
            QAccessible::deleteAccessibleInterface(id);
    }

    [[nodiscard]] QVector<PaintedControl> Controls() const
    {
        return isValid() ? _controls->AccessibleControls() : QVector<PaintedControl>{};
    }
    [[nodiscard]] QWidget* Widget() const
    {
        return widget();
    }

    [[nodiscard]] int childCount() const override
    {
        return static_cast<int>(Controls().size());
    }
    [[nodiscard]] QAccessibleInterface* child(int index) const override
    {
        if (index < 0 || index >= childCount())
            return nullptr;
        auto it = _children.find(index);
        if (it == _children.end())
        {
            // Registered: Qt's cache owns it and hands it to the screen reader by id; deleted with this one
            auto* child = new PaintedChildAccessible(const_cast<PaintedWidgetAccessible*>(this), index);
            it = _children.emplace(index, QAccessible::registerAccessibleInterface(child)).first;
        }
        return QAccessible::accessibleInterface(it->second);
    }
    [[nodiscard]] int indexOfChild(const QAccessibleInterface* child) const override
    {
        for (const auto& [index, id] : _children)
            if (QAccessible::accessibleInterface(id) == child)
                return index;
        return -1;
    }
    [[nodiscard]] QAccessibleInterface* childAt(int x, int y) const override
    {
        const QPoint local = widget()->mapFromGlobal(QPoint(x, y));
        const QVector<PaintedControl> controls = Controls();
        for (int i = 0; i < controls.size(); ++i)
            if (controls[i].rect.contains(local))
                return child(i);
        return nullptr;
    }

private:
    const PaintedControls* _controls;
    mutable std::map<int, QAccessible::Id> _children;
};

bool PaintedChildAccessible::isValid() const
{
    return _parent->isValid() && _index < _parent->childCount();
}

QWindow* PaintedChildAccessible::window() const
{
    return _parent->window();
}

QAccessibleInterface* PaintedChildAccessible::parent() const
{
    return _parent;
}

QRect PaintedChildAccessible::rect() const
{
    const PaintedControl c = Control();
    if (!_parent->isValid() || c.rect.isNull())
        return {};
    return QRect(_parent->Widget()->mapToGlobal(c.rect.topLeft()), c.rect.size());
}

PaintedControl PaintedChildAccessible::Control() const
{
    const QVector<PaintedControl> controls = _parent->Controls();
    return _index < controls.size() ? controls[_index] : PaintedControl{};
}

QAccessibleInterface* Factory(const QString&, QObject* object)
{
    auto* widget = qobject_cast<QWidget*>(object);
    if (widget == nullptr)
        return nullptr;
    if (const auto* controls = dynamic_cast<const PaintedControls*>(widget))
        return new PaintedWidgetAccessible(widget, controls);
    return nullptr;
}

}  // namespace

void InstallAccessibility()
{
    static bool installed = false;
    if (!installed)
        QAccessible::installFactory(Factory);
    installed = true;
}

}  // namespace studio
