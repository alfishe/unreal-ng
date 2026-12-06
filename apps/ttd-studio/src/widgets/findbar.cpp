#include "widgets/findbar.h"

#include "model/causechain.h"
#include "widgets/theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringListModel>
#include <QToolButton>

namespace studio
{
namespace
{
QLineEdit* Field(const QString& placeholder, int width, QWidget* parent)
{
    auto* edit = new QLineEdit(parent);
    edit->setPlaceholderText(placeholder);
    edit->setFixedWidth(width);
    return edit;
}

QComboBox* Choice(const QList<QPair<QString, QString>>& items, QWidget* parent)
{
    auto* combo = new QComboBox(parent);
    for (const auto& [label, data] : items)
        combo->addItem(label, data);
    return combo;
}

QWidget* Group(std::initializer_list<QWidget*> widgets, QWidget* parent)
{
    auto* group = new QWidget(parent);
    auto* row = new QHBoxLayout(group);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    for (QWidget* w : widgets)
        row->addWidget(w);
    row->addStretch(1);
    return group;
}

void SelectData(QComboBox* combo, const QString& data)
{
    const int i = combo->findData(data);
    if (i >= 0)
        combo->setCurrentIndex(i);
}

const QStringList kKinds = {QStringLiteral("mem"),    QStringLiteral("exec"), QStringLiteral("port"),
                            QStringLiteral("border"), QStringLiteral("key"),  QStringLiteral("screen")};
}  // namespace

FindBar::FindBar(Finder& finder, CauseChain& why, QWidget* parent) : QWidget(parent), _finder(finder), _why(why)
{
    setAccessibleName(QStringLiteral("Find bar"));
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(10, 5, 8, 5);
    row->setSpacing(6);

    _mode = Choice({{QStringLiteral("Find"), QStringLiteral("find")}, {QStringLiteral("Why"), QStringLiteral("why")}}, this);
    _mode->setToolTip(QStringLiteral("Find: when did it happen. Why: where a value came from"));
    row->addWidget(_mode);
    _kind = Choice({{QStringLiteral("Memory"), QStringLiteral("mem")},
                    {QStringLiteral("Code"), QStringLiteral("exec")},
                    {QStringLiteral("Port"), QStringLiteral("port")},
                    {QStringLiteral("Border"), QStringLiteral("border")},
                    {QStringLiteral("Key"), QStringLiteral("key")},
                    {QStringLiteral("Screen"), QStringLiteral("screen")}},
                   this);
    row->addWidget(_kind);

    _fields = new QStackedWidget(this);
    // Memory: address, size, condition, value / bit, exact
    _memAddr = Field(QStringLiteral("address or label"), 130, this);
    _memPage = Field(QStringLiteral("page (mapped)"), 95, this);
    _memPage->setToolTip(QStringLiteral("A physical page (0..255 or rom): the address's offset in that page, wherever it "
                                        "is mapped. Empty: the page mapped at the address at each moment"));
    _memSize = Choice({{QStringLiteral("byte"), QStringLiteral("1")}, {QStringLiteral("word"), QStringLiteral("2")}}, this);
    _memCond = Choice({{QStringLiteral("changed"), QStringLiteral("changed")},
                       {QStringLiteral("becomes"), QStringLiteral("becomes")},
                       {QStringLiteral("equals"), QStringLiteral("equals")},
                       {QStringLiteral("differs from"), QStringLiteral("differs")},
                       {QStringLiteral("increased"), QStringLiteral("increased")},
                       {QStringLiteral("decreased"), QStringLiteral("decreased")},
                       {QStringLiteral("bit set"), QStringLiteral("bit_set")},
                       {QStringLiteral("bit clear"), QStringLiteral("bit_clear")}},
                      this);
    _memValue = Field(QStringLiteral("value"), 70, this);
    _memBit = new QSpinBox(this);
    _memBit->setRange(0, 15);
    _memBit->setPrefix(QStringLiteral("bit "));
    _memExact = new QCheckBox(QStringLiteral("every write"), this);
    _memExact->setToolTip(QStringLiteral("Every write, also a value undone before the frame ends (slower)"));
    _fields->addWidget(Group({_memAddr, _memPage, _memSize, _memCond, _memValue, _memBit, _memExact}, this));
    // Code: an address or a range
    _execFrom = Field(QStringLiteral("address or label"), 130, this);
    _execTo = Field(QStringLiteral("to (optional)"), 130, this);
    _execPage = Field(QStringLiteral("page (mapped)"), 95, this);
    _execPage->setToolTip(_memPage->toolTip());
    _fields->addWidget(Group({_execFrom, _execTo, _execPage}, this));
    // Port: direction, port, mask, value
    _portDir = Choice({{QStringLiteral("out"), QStringLiteral("out")}, {QStringLiteral("in"), QStringLiteral("in")}}, this);
    _port = Field(QStringLiteral("port #FE"), 90, this);
    _portMask = Field(QStringLiteral("mask"), 70, this);
    _portValue = Field(QStringLiteral("value"), 70, this);
    _fields->addWidget(Group({_portDir, _port, _portMask, _portValue}, this));
    // Border: a colour, or any change
    _border = Field(QStringLiteral("colour (any)"), 100, this);
    _fields->addWidget(Group({_border}, this));
    // Key: a key, pressed or released
    _key = Field(QStringLiteral("key (any)"), 100, this);
    _keyPressed = Choice({{QStringLiteral("pressed"), QStringLiteral("1")}, {QStringLiteral("released"), QStringLiteral("0")}}, this);
    _fields->addWidget(Group({_key, _keyPressed}, this));
    // Screen: changed by at least N %, or cleared
    _screenCond = Choice({{QStringLiteral("changed by"), QStringLiteral("change")}, {QStringLiteral("cleared"), QStringLiteral("cleared")}}, this);
    _screenMin = new QSpinBox(this);
    _screenMin->setRange(1, 100);
    _screenMin->setValue(50);
    _screenMin->setSuffix(QStringLiteral(" %"));
    _fields->addWidget(Group({_screenCond, _screenMin}, this));
    // Why: a byte or a register at the playhead
    _whyTarget = Field(QStringLiteral("address #5C78, register HL or a label"), 240, this);
    _fields->addWidget(Group({_whyTarget}, this));
    // The address fields complete the emulator's labels
    _labelNames = new QStringListModel(this);
    for (QLineEdit* edit : {_memAddr, _execFrom, _execTo, _whyTarget})
    {
        auto* completer = new QCompleter(_labelNames, edit);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setFilterMode(Qt::MatchContains);
        completer->setMaxVisibleItems(12);
        edit->setCompleter(completer);
    }
    row->addWidget(_fields);

    _previous = new QPushButton(QStringLiteral("◀"), this);
    _previous->setToolTip(QStringLiteral("The hit before the playhead (Shift+F3)"));
    _next = new QPushButton(QStringLiteral("▶"), this);
    _next->setToolTip(QStringLiteral("The hit after the playhead (Enter, F3)"));
    _all = new QPushButton(QStringLiteral("All"), this);
    _all->setToolTip(QStringLiteral("Every hit of the branch"));
    _ask = new QPushButton(QStringLiteral("Why?"), this);
    _ask->setToolTip(QStringLiteral("The cause chain of the value at the playhead (Enter)"));
    _stop = new QPushButton(QStringLiteral("Stop"), this);
    _stop->setToolTip(QStringLiteral("Stop after the window being searched (Esc)"));
    for (QPushButton* b : {_previous, _next, _all, _ask, _stop})
    {
        b->setAutoDefault(false);
        b->setFocusPolicy(Qt::TabFocus);
        row->addWidget(b);
    }
    _history = new QToolButton(this);
    _history->setText(QStringLiteral("History"));
    _history->setToolTip(QStringLiteral("The last ten searches"));
    row->addWidget(_history);
    _status = new QLabel(this);
    _status->setMinimumWidth(120);
    row->addWidget(_status, 1);
    _close = new QToolButton(this);
    _close->setText(QStringLiteral("✕"));
    _close->setToolTip(QStringLiteral("Close the find bar (Esc)"));
    row->addWidget(_close);

    connect(_mode, &QComboBox::currentIndexChanged, this, &FindBar::SyncMode);
    connect(_kind, &QComboBox::currentIndexChanged, this, &FindBar::SyncKind);
    connect(_memCond, &QComboBox::currentIndexChanged, this, &FindBar::SyncKind);
    connect(_screenCond, &QComboBox::currentIndexChanged, this, &FindBar::SyncKind);
    connect(_previous, &QPushButton::clicked, this, [this] { Run(Finder::Mode::Previous); });
    connect(_next, &QPushButton::clicked, this, [this] { Run(Finder::Mode::Next); });
    connect(_all, &QPushButton::clicked, this, [this] { Run(Finder::Mode::All); });
    connect(_ask, &QPushButton::clicked, this, [this] { Run(Finder::Mode::Next); });
    connect(_stop, &QPushButton::clicked, &_finder, &Finder::Stop);
    connect(_history, &QToolButton::clicked, this, &FindBar::ShowHistory);
    connect(_close, &QToolButton::clicked, this, [this] {
        hide();
        emit closed();
    });
    connect(&_finder, &Finder::changed, this, &FindBar::SyncStatus);
    connect(&_why, &CauseChain::changed, this, &FindBar::SyncStatus);
    SyncMode();
    hide();
}

bool FindBar::WhyMode() const
{
    return _mode->currentData().toString() == QLatin1String("why");
}

void FindBar::SetLabelSource(Watches* source)
{
    if (_labelSource != nullptr)
        disconnect(_labelSource, nullptr, this, nullptr);
    _labelSource = source;
    if (_labelSource != nullptr)
        connect(_labelSource, &Watches::labelsChanged, this, &FindBar::SyncLabels);
    SyncLabels();
}

void FindBar::SyncLabels()
{
    QStringList names;
    if (_labelSource != nullptr)
        for (const WatchLabel& label : _labelSource->Labels())
            names << label.name;
    _labelNames->setStringList(names);
}

void FindBar::ReadLabels()
{
    if (_labelSource != nullptr)
        _labelSource->ReadLabels();
}

void FindBar::OpenFind()
{
    _mode->setCurrentIndex(0);
    ReadLabels();
    show();
    QLineEdit* first = _fields->currentWidget()->findChild<QLineEdit*>();
    if (first != nullptr)
    {
        first->setFocus();
        first->selectAll();
    }
    else
        _kind->setFocus();
}

void FindBar::OpenWhy()
{
    _mode->setCurrentIndex(1);
    ReadLabels();
    show();
    _whyTarget->setFocus();
    _whyTarget->selectAll();
}

void FindBar::Escape()
{
    if (_finder.Busy())
    {
        _finder.Stop();
        return;
    }
    hide();
    emit closed();
}

void FindBar::SyncMode()
{
    const bool why = WhyMode();
    _kind->setVisible(!why);
    for (QWidget* w : {static_cast<QWidget*>(_previous), static_cast<QWidget*>(_next), static_cast<QWidget*>(_all),
                       static_cast<QWidget*>(_history)})
        w->setVisible(!why);
    _ask->setVisible(why);
    SyncKind();
}

void FindBar::SyncKind()
{
    if (WhyMode())
    {
        _fields->setCurrentIndex(static_cast<int>(kKinds.size()));
        SyncStatus();
        return;
    }
    _fields->setCurrentIndex(_kind->currentIndex());
    const QString cond = _memCond->currentData().toString();
    const bool valued = cond == QLatin1String("becomes") || cond == QLatin1String("equals") || cond == QLatin1String("differs");
    _memValue->setVisible(valued);
    _memBit->setVisible(cond == QLatin1String("bit_set") || cond == QLatin1String("bit_clear"));
    _screenMin->setVisible(_screenCond->currentData().toString() == QLatin1String("change"));
    SyncStatus();
}

void FindBar::SyncStatus()
{
    const bool why = WhyMode();
    _stop->setVisible(!why && _finder.Busy());
    QString text = why ? _why.Status() : _finder.Status();
    if (!why && _finder.Busy() && _finder.Progress() > 0)
        text += QStringLiteral(" · %1%").arg(static_cast<int>(_finder.Progress() * 100));
    if (!why && !_finder.Busy() && !_finder.Hits().isEmpty() && _finder.Selected() >= 0)
        text = QStringLiteral("hit %1 of %2 · %3").arg(_finder.Selected() + 1).arg(_finder.Hits().size()).arg(text);
    _status->setText(text);
    _history->setEnabled(!_finder.History().isEmpty());
}

QString FindBar::ResolveAddress(const QString& text, const QVector<WatchLabel>& labels)
{
    qint64 number = 0;
    if (text.trimmed().isEmpty() || ParseNumber(text, number))
        return text;
    if (const WatchLabel* label = FindLabel(labels, text.trimmed()))
        return QStringLiteral("#%1").arg(label->address, 4, 16, QLatin1Char('0')).toUpper();
    return text;
}

FindQuery FindBar::Query() const
{
    FindQuery q = TypedQuery();
    const QVector<WatchLabel> none;
    const QVector<WatchLabel>& labels = _labelSource != nullptr ? _labelSource->Labels() : none;
    if (q.kind == QLatin1String("mem") || q.kind == QLatin1String("exec"))
    {
        q.addr = ResolveAddress(q.addr, labels);
        q.addrTo = ResolveAddress(q.addrTo, labels);
    }
    return q;
}

FindQuery FindBar::TypedQuery() const
{
    FindQuery q;
    q.kind = _kind->currentData().toString();
    if (q.kind == QLatin1String("mem"))
    {
        q.addr = _memAddr->text();
        q.page = _memPage->text().trimmed();
        q.word = _memSize->currentData().toString() == QLatin1String("2");
        q.cond = _memCond->currentData().toString();
        q.value = _memValue->text();
        q.bit = _memBit->value();
        q.exact = _memExact->isChecked();
    }
    else if (q.kind == QLatin1String("exec"))
    {
        q.addr = _execFrom->text();
        q.addrTo = _execTo->text();
        q.page = _execPage->text().trimmed();
    }
    else if (q.kind == QLatin1String("port"))
    {
        q.dir = _portDir->currentData().toString();
        q.port = _port->text();
        q.portMask = _portMask->text();
        q.value = _portValue->text();
    }
    else if (q.kind == QLatin1String("border"))
        q.value = _border->text();
    else if (q.kind == QLatin1String("key"))
    {
        q.key = _key->text();
        q.pressed = _keyPressed->currentData().toString() == QLatin1String("1");
    }
    else if (q.kind == QLatin1String("screen"))
    {
        q.cond = _screenCond->currentData().toString();
        q.minChanged = _screenMin->value();
    }
    return q;
}

void FindBar::SetQuery(const FindQuery& q)
{
    _mode->setCurrentIndex(0);
    SelectData(_kind, q.kind);
    if (q.kind == QLatin1String("mem"))
    {
        _memAddr->setText(q.addr);
        _memPage->setText(q.page);
        SelectData(_memSize, q.word ? QStringLiteral("2") : QStringLiteral("1"));
        SelectData(_memCond, q.cond);
        _memValue->setText(q.value);
        _memBit->setValue(q.bit);
        _memExact->setChecked(q.exact);
    }
    else if (q.kind == QLatin1String("exec"))
    {
        _execFrom->setText(q.addr);
        _execTo->setText(q.addrTo);
        _execPage->setText(q.page);
    }
    else if (q.kind == QLatin1String("port"))
    {
        SelectData(_portDir, q.dir);
        _port->setText(q.port);
        _portMask->setText(q.portMask);
        _portValue->setText(q.value);
    }
    else if (q.kind == QLatin1String("border"))
        _border->setText(q.value);
    else if (q.kind == QLatin1String("key"))
    {
        _key->setText(q.key);
        SelectData(_keyPressed, q.pressed ? QStringLiteral("1") : QStringLiteral("0"));
    }
    else if (q.kind == QLatin1String("screen"))
    {
        SelectData(_screenCond, q.cond);
        _screenMin->setValue(q.minChanged);
    }
    SyncKind();
}

bool FindBar::ParseWhyTarget(const QString& text, WhyTarget& target, const QVector<WatchLabel>& labels)
{
    const QString t = text.trimmed();
    target = WhyTarget{};
    static const QRegularExpression reg(QStringLiteral(R"(^(?:[ABCDEFHLIR]|AF|BC|DE|HL|IX|IY|SP|IXH|IXL|IYH|IYL|AF'|BC'|DE'|HL'|[ABCDEHL]')$)"),
                                        QRegularExpression::CaseInsensitiveOption);
    if (reg.match(t).hasMatch())
    {
        target.memory = false;
        target.reg = t.toUpper();
        return true;
    }
    qint64 addr = 0;
    if (!ParseNumber(t, addr))
    {
        const WatchLabel* label = FindLabel(labels, t);
        if (label == nullptr)
            return false;
        addr = label->address;
    }
    if (addr > 0xFFFF)
        return false;
    target.memory = true;
    target.addr = static_cast<int>(addr);
    return true;
}

void FindBar::Run(Finder::Mode mode)
{
    if (WhyMode())
    {
        const QVector<WatchLabel> none;
        WhyTarget target;
        if (!ParseWhyTarget(_whyTarget->text(), target, _labelSource != nullptr ? _labelSource->Labels() : none))
        {
            _status->setText(QStringLiteral("an address (#5C78), a register (A, HL, IX...) or a label"));
            return;
        }
        _why.Ask(target);
        return;
    }
    // A name that is no label (yet): said here, not as "not a number"
    const FindQuery typed = TypedQuery();
    const FindQuery query = Query();
    if (query.kind == QLatin1String("mem") || query.kind == QLatin1String("exec"))
        for (const auto& [was, now] : {std::pair{typed.addr, query.addr}, std::pair{typed.addrTo, query.addrTo}})
        {
            qint64 number = 0;
            if (!now.trimmed().isEmpty() && !ParseNumber(now, number))
            {
                _status->setText(QStringLiteral("%1: not a number (#5C78) or a known label").arg(was.trimmed()));
                return;
            }
        }
    _finder.Find(query, mode);
}

void FindBar::ShowHistory()
{
    QMenu menu(this);
    for (const FindQuery& q : _finder.History())
        connect(menu.addAction(q.Describe()), &QAction::triggered, this, [this, q] { SetQuery(q); });
    menu.exec(_history->mapToGlobal(QPoint(0, _history->height())));
}

void FindBar::keyPressEvent(QKeyEvent* event)
{
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    switch (event->key())
    {
        case Qt::Key_Return:
        case Qt::Key_Enter:
            Run(shift ? Finder::Mode::Previous : Finder::Mode::Next);
            return;
        case Qt::Key_F3:
            Run(shift ? Finder::Mode::Previous : Finder::Mode::Next);
            return;
        case Qt::Key_Escape:
            Escape();
            return;
        default:
            QWidget::keyPressEvent(event);
    }
}

void FindBar::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter p(this);
    p.fillRect(rect(), theme::kPanel);
    p.setPen(QPen(theme::kLine, 1));
    p.drawLine(QPointF(0, height() - 0.5), QPointF(width(), height() - 0.5));
}

}  // namespace studio
