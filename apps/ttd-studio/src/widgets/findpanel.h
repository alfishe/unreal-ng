// The Found and Why tabs (README §7.2, 7.3), next to the inspector while a search or a chain is open. Found: a row per
// hit (frame:T, PC, the instruction, before -> after, why); a click moves the playhead there, its menu asks Why? of the
// byte it wrote. Why: the cause chain as a tree (kind, name, value, frame:T, PC, the instruction, the stop); a click
// moves the playhead to the link's moment, Follow (the last column of a link that stopped for depth or the link limit)
// grafts its inputs' chains under it.
#pragma once

#include <QWidget>

class QTabWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace studio
{

class CauseChain;
class Finder;

class FindPanel : public QWidget
{
    Q_OBJECT

public:
    FindPanel(Finder& finder, CauseChain& why, QWidget* parent = nullptr);

    /// Something to show: a search or a chain is open
    [[nodiscard]] bool HasContent() const;
    void ShowFound();
    void ShowWhy();
    [[nodiscard]] QTreeWidget* FoundList() const
    {
        return _found;
    }
    [[nodiscard]] QTreeWidget* WhyTree() const
    {
        return _whyTree;
    }

    static constexpr int kFollowColumn = 7;

signals:
    /// Shown or hidden content changed (the window shows or hides the panel)
    void contentChanged();
    /// *Watch this* on a Memory hit or a memory link of the chain: the add-watch form for that address
    void watchRequested(const QString& address);

private:
    void FillFound();
    void FillWhy();
    void Restyle();
    void FoundMenu(const QPoint& at);
    void WhyMenu(const QPoint& at);

    Finder& _finder;
    CauseChain& _why;
    QTabWidget* _tabs = nullptr;
    QTreeWidget* _found = nullptr;
    QTreeWidget* _whyTree = nullptr;
    bool _filling = false;
};

}  // namespace studio
