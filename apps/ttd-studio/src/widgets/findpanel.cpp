#include "widgets/findpanel.h"

#include "model/causechain.h"
#include "model/finder.h"
#include "widgets/theme.h"

#include <QHeaderView>
#include <QMenu>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace studio
{
namespace
{
QString Hex(int value, int digits)
{
    return QStringLiteral("#%1").arg(value, digits, 16, QLatin1Char('0')).toUpper();
}

QString Moment(qint64 frame, qint64 tinframe)
{
    return QStringLiteral("%1:%2").arg(frame).arg(tinframe);
}

QTreeWidget* List(const QStringList& columns, QWidget* parent)
{
    auto* tree = new QTreeWidget(parent);
    tree->setHeaderLabels(columns);
    tree->setRootIsDecorated(false);
    tree->setUniformRowHeights(true);
    tree->setAllColumnsShowFocus(true);
    tree->setSelectionMode(QAbstractItemView::SingleSelection);
    tree->header()->setStretchLastSection(true);
    tree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    return tree;
}
}  // namespace

FindPanel::FindPanel(Finder& finder, CauseChain& why, QWidget* parent) : QWidget(parent), _finder(finder), _why(why)
{
    setAccessibleName(QStringLiteral("Found and Why"));
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    _tabs = new QTabWidget(this);
    _tabs->setDocumentMode(true);
    column->addWidget(_tabs);

    _found = List({QStringLiteral("Frame:T"), QStringLiteral("PC"), QStringLiteral("Instruction"),
                   QStringLiteral("Before → after"), QStringLiteral("Why")},
                  this);
    _found->setAccessibleName(QStringLiteral("Found"));
    _found->setContextMenuPolicy(Qt::CustomContextMenu);
    _tabs->addTab(_found, QStringLiteral("Found"));
    _whyTree = List({QStringLiteral("Kind"), QStringLiteral("Name"), QStringLiteral("Value"), QStringLiteral("Frame:T"),
                     QStringLiteral("PC"), QStringLiteral("Instruction"), QStringLiteral("Stop"), QString()},
                    this);
    _whyTree->setAccessibleName(QStringLiteral("Why"));
    _whyTree->setRootIsDecorated(true);
    _tabs->addTab(_whyTree, QStringLiteral("Why"));

    connect(&_finder, &Finder::changed, this, &FindPanel::FillFound);
    connect(&_why, &CauseChain::changed, this, &FindPanel::FillWhy);
    connect(_found, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        if (!_filling)
            _finder.Select(item->data(0, Qt::UserRole).toInt());
    });
    connect(_found, &QTreeWidget::customContextMenuRequested, this, &FindPanel::FoundMenu);
    _whyTree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(_whyTree, &QTreeWidget::customContextMenuRequested, this, &FindPanel::WhyMenu);
    connect(_whyTree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int column) {
        if (_filling)
            return;
        const int link = item->data(0, Qt::UserRole).toInt();
        if (column == kFollowColumn && link >= 0 && link < _why.Links().size() && _why.Links()[link].CanFollow())
            _why.Follow(link);
        else
            _why.Select(link);
    });
    FillFound();
    FillWhy();
}

bool FindPanel::HasContent() const
{
    return _finder.HasQuery() || _why.HasChain();
}

void FindPanel::ShowFound()
{
    _tabs->setCurrentWidget(_found);
}

void FindPanel::ShowWhy()
{
    _tabs->setCurrentWidget(_whyTree);
}

void FindPanel::FillFound()
{
    _filling = true;
    const QVector<FoundHit>& hits = _finder.Hits();
    // Hits only grow during a walk: rebuild when they changed in number, else just the selection
    if (_found->topLevelItemCount() != hits.size())
    {
        _found->clear();
        QList<QTreeWidgetItem*> items;
        items.reserve(hits.size());
        for (int i = 0; i < hits.size(); ++i)
        {
            const FoundHit& h = hits[i];
            auto* item = new QTreeWidgetItem;
            item->setData(0, Qt::UserRole, i);
            item->setText(0, Moment(h.frame, h.tinframe));
            item->setText(1, h.pc >= 0 ? Hex(h.pc, 4) : QString());
            item->setText(2, h.text);
            item->setText(3, h.before >= 0 ? QStringLiteral("%1 → %2").arg(Hex(h.before, 2), Hex(h.after, 2)) : QString());
            item->setText(4, h.device ? QStringLiteral("%1 (not the CPU)").arg(h.why) : h.why);
            for (int c : {0, 1, 2, 3})
                item->setFont(c, theme::Mono(10.5));
            items.append(item);
        }
        _found->addTopLevelItems(items);
    }
    _found->clearSelection();
    if (QTreeWidgetItem* item = _found->topLevelItem(_finder.Selected()))
    {
        item->setSelected(true);
        _found->scrollToItem(item);
    }
    _tabs->setTabText(0, hits.isEmpty() ? QStringLiteral("Found") : QStringLiteral("Found %1").arg(hits.size()));
    _filling = false;
    emit contentChanged();
}

void FindPanel::FillWhy()
{
    _filling = true;
    _whyTree->clear();
    const QVector<WhyLink>& links = _why.Links();
    QVector<QTreeWidgetItem*> items(links.size(), nullptr);
    for (int i : _why.TreeOrder())
    {
        const WhyLink& l = links[i];
        auto* item = new QTreeWidgetItem;
        item->setData(0, Qt::UserRole, i);
        item->setText(0, l.kind);
        item->setText(1, l.name);
        item->setText(2, Hex(l.value, l.value > 0xFF ? 4 : 2));
        item->setText(3, l.hasMoment ? Moment(l.frame, l.tinframe) : QString());
        item->setText(4, l.pc >= 0 ? Hex(l.pc, 4) : QString());
        item->setText(5, l.detail.isEmpty() ? l.text : (l.text.isEmpty() ? l.detail : l.text + QStringLiteral(" · ") + l.detail));
        item->setText(6, l.stop);
        if (l.CanFollow())
        {
            item->setText(kFollowColumn, QStringLiteral("Follow ▸"));
            item->setForeground(kFollowColumn, theme::kAccent);
            item->setToolTip(kFollowColumn, QStringLiteral("Ask on from this link: %1").arg(l.inputs.join(QStringLiteral(", "))));
        }
        for (int c : {1, 2, 3, 4, 5})
            item->setFont(c, theme::Mono(10.5));
        if (l.parent >= 0 && l.parent < items.size() && items[l.parent] != nullptr)
            items[l.parent]->addChild(item);
        else
            _whyTree->addTopLevelItem(item);
        items[i] = item;
        if (i == _why.Selected())
            item->setSelected(true);
    }
    _whyTree->expandAll();
    _tabs->setTabText(1, links.isEmpty() ? QStringLiteral("Why") : QStringLiteral("Why %1").arg(links.size()));
    _filling = false;
    emit contentChanged();
}

void FindPanel::FoundMenu(const QPoint& at)
{
    QTreeWidgetItem* item = _found->itemAt(at);
    if (item == nullptr)
        return;
    const int index = item->data(0, Qt::UserRole).toInt();
    if (index < 0 || index >= _finder.Hits().size())
        return;
    const FoundHit hit = _finder.Hits()[index];
    QMenu menu(this);
    connect(menu.addAction(QStringLiteral("Go there")), &QAction::triggered, this, [this, index] { _finder.Select(index); });
    const FindQuery& q = _finder.Query();
    qint64 addr = 0;
    if (q.kind == QLatin1String("mem") && ParseNumber(q.addr, addr))
    {
        // The byte it wrote, after the write: the chain of the value the hit put there
        QAction* why = menu.addAction(QStringLiteral("Why this value?"));
        connect(why, &QAction::triggered, this, [this, hit, addr] {
            WhyTarget target;
            target.addr = static_cast<int>(addr);
            _why.AskAfterInstruction(target, hit.frame, hit.tinframe);
            ShowWhy();
        });
        connect(menu.addAction(QStringLiteral("Watch this…")), &QAction::triggered, this,
                [this, address = q.addr] { emit watchRequested(address); });
    }
    menu.exec(_found->viewport()->mapToGlobal(at));
}

void FindPanel::WhyMenu(const QPoint& at)
{
    QTreeWidgetItem* item = _whyTree->itemAt(at);
    if (item == nullptr)
        return;
    const int index = item->data(0, Qt::UserRole).toInt();
    if (index < 0 || index >= _why.Links().size())
        return;
    const WhyLink link = _why.Links()[index];
    QMenu menu(this);
    if (link.hasMoment)
        connect(menu.addAction(QStringLiteral("Go there")), &QAction::triggered, this, [this, index] { _why.Select(index); });
    if (link.CanFollow())
        connect(menu.addAction(QStringLiteral("Follow")), &QAction::triggered, this, [this, index] { _why.Follow(index); });
    int address = 0;
    if (link.Address(address))
        connect(menu.addAction(QStringLiteral("Watch this…")), &QAction::triggered, this, [this, address] {
            emit watchRequested(QStringLiteral("#%1").arg(address, 4, 16, QLatin1Char('0')).toUpper());
        });
    if (!menu.isEmpty())
        menu.exec(_whyTree->viewport()->mapToGlobal(at));
}

}  // namespace studio
