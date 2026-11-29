#include "devicetabs.h"

#include <QSignalBlocker>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

#include <map>

#include "debugger/boardpane.h"
#include "debugger/boards/debugboards.h"
#include "widgets/tabscrollarrows.h"

namespace
{
QString Str(const StateNode& node, const char* key)
{
    const StateNode* v = node.isObject() ? node.find(key) : nullptr;
    return v && v->kind == StateNode::Kind::String ? QString::fromStdString(v->s) : QString();
}
}  // namespace

DeviceTabs::DeviceTabs(QWidget* parent) : QWidget(parent)
{
    setObjectName("debuggerDeviceTabs");
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    _tabs = new QTabWidget(this);
    _tabs->setObjectName("deviceBoardTabs");
    _tabs->setDocumentMode(true);
    // The bar scrolls instead of growing (a Next lists some 30 boards): an arrow at each end, the wheel switches
    UseEndScrollArrows(_tabs->tabBar());
    UseWheelToSwitchTabs(_tabs->tabBar());
    layout->addWidget(_tabs);
    connect(_tabs, &QTabWidget::currentChanged, this, [this]() { emit currentChanged(); });
}

std::vector<DeviceTabs::Board> DeviceTabs::List(EmulatorContext* context)
{
    std::vector<Board> out;
    if (!context)
        return out;
    const DebugBoardReply reply = DebugBoards::List(context);
    const StateNode* boards = reply.body.isObject() ? reply.body.find("boards") : nullptr;
    if (!boards || !boards->isArray())
        return out;
    for (const StateNode& b : boards->items)
    {
        Board board;
        board.id = Str(b, "id").toStdString();
        board.title = Str(b, "title");
        board.device = Str(b, "device");
        board.source = Str(b, "source");
        board.cpu = Str(b, "cpu");
        if (!board.id.empty())
            out.push_back(std::move(board));
    }
    return out;
}

QString DeviceTabs::Tooltip(const Board& board)
{
    QString tip = board.title + QStringLiteral(" (") + QString::fromStdString(board.id) + QLatin1Char(')');
    if (!board.device.isEmpty())
        tip += QStringLiteral("\n") + board.device;
    if (!board.cpu.isEmpty() && board.cpu != QLatin1String("main"))
        tip += QStringLiteral("\nCPU ") + board.cpu;
    tip += board.source == QLatin1String("catalog") ? tr("\nThe device report as a board (board %1 on every plane)")
                                                         .arg(QString::fromStdString(board.id))
                                                   : tr("\nA device board (board %1 on every plane)").arg(QString::fromStdString(board.id));
    return tip;
}

bool DeviceTabs::setBoards(const std::vector<Board>& boards)
{
    std::vector<std::string> ids;
    ids.reserve(boards.size());
    for (const Board& b : boards)
        ids.push_back(b.id);
    if (ids == _ids)
    {
        // The same boards: the panes stay, the tooltips follow the devices' summaries
        for (size_t i = 0; i < boards.size(); i++)
            _tabs->setTabToolTip(static_cast<int>(i), Tooltip(boards[i]));
        return false;
    }

    const std::string front = _tabs->currentIndex() >= 0 && static_cast<size_t>(_tabs->currentIndex()) < _ids.size()
                                  ? _ids[static_cast<size_t>(_tabs->currentIndex())]
                                  : std::string();
    std::map<std::string, BoardPane*> kept;
    for (size_t i = 0; i < _ids.size(); i++)
        kept[_ids[i]] = qobject_cast<BoardPane*>(_tabs->widget(static_cast<int>(i)));

    {
        const QSignalBlocker block(_tabs);  // one currentChanged at the end, not one per tab moved
        _tabs->setUpdatesEnabled(false);
        while (_tabs->count() > 0)
            _tabs->removeTab(0);
        int frontIndex = 0;
        for (const Board& b : boards)
        {
            BoardPane* pane = nullptr;
            if (auto found = kept.find(b.id); found != kept.end())
            {
                pane = found->second;
                kept.erase(found);
            }
            if (!pane)
            {
                pane = new BoardPane({BoardPane::Part{b.id, "", {}, true}}, BoardPane::Blocks::Columns, _tabs);
                pane->setObjectName(QString::fromStdString("board:" + b.id));
                connect(pane, &BoardPane::actionRequested, this,
                        [this, pane](const QString& board, const QString& action, const QString& arg) {
                            emit actionRequested(pane, board, action, arg);
                        });
            }
            const int index = _tabs->addTab(pane, ShortTabTitle(b.title.isEmpty() ? QString::fromStdString(b.id) : b.title));
            _tabs->setTabToolTip(index, Tooltip(b));
            if (b.id == front)
                frontIndex = index;
        }
        for (auto& gone : kept)
            delete gone.second;
        _ids = std::move(ids);
        if (_tabs->count() > 0)
            _tabs->setCurrentIndex(frontIndex);
        _tabs->setUpdatesEnabled(true);
    }
    // Another board in front (the old one gone, or the first list): the owner reads it
    const BoardPane* now = currentPane();
    if (!now || now->objectName() != QString::fromStdString("board:" + front))
        emit currentChanged();
    return true;
}

void DeviceTabs::refresh(EmulatorContext* context, bool live)
{
    if (BoardPane* pane = currentPane())
        pane->refresh(context, live);
}

void DeviceTabs::clearMarks()
{
    for (int i = 0; i < _tabs->count(); i++)
        if (BoardPane* pane = qobject_cast<BoardPane*>(_tabs->widget(i)))
            pane->clearMarks();
}

int DeviceTabs::count() const
{
    return _tabs->count();
}

BoardPane* DeviceTabs::pane(const QString& id) const
{
    for (size_t i = 0; i < _ids.size(); i++)
        if (QString::fromStdString(_ids[i]) == id)
            return qobject_cast<BoardPane*>(_tabs->widget(static_cast<int>(i)));
    return nullptr;
}

BoardPane* DeviceTabs::currentPane() const
{
    return qobject_cast<BoardPane*>(_tabs->currentWidget());
}

#include "moc_devicetabs.cpp"
