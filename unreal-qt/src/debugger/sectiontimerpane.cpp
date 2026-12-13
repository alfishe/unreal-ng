#include "sectiontimerpane.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>

#include <algorithm>

#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/notifications.h"

/// One line of text that never asks for its width: drawn elided, the full text in its tooltip
class SectionTimerElidedLabel : public QLabel
{
public:
    explicit SectionTimerElidedLabel(QWidget* parent) : QLabel(parent) {}
    void setFullText(const QString& text, const QString& tooltip = QString())
    {
        const QString& tip = tooltip.isEmpty() ? text : tooltip;
        if (toolTip() != tip)
            setToolTip(tip);
        if (text == _full)
            return;
        _full = text;
        update();
    }
    const QString& fullText() const { return _full; }
    QSize minimumSizeHint() const override { return QSize(0, fontMetrics().height() + 2); }
    QSize sizeHint() const override
    {
        return QSize(std::min(fontMetrics().horizontalAdvance(_full), 160), fontMetrics().height() + 2);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        painter.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter,
                         fontMetrics().elidedText(_full, Qt::ElideRight, width()));
    }

private:
    QString _full;
};

namespace
{
QString Hex(uint32_t value, int digits = 4)
{
    return QLatin1Char('#') + QString::number(value, 16).toUpper().rightJustified(digits, QLatin1Char('0'));
}

void Put(QTableWidget* table, int row, int column, const QString& text, const QString& tooltip = QString())
{
    QTableWidgetItem* item = table->item(row, column);
    if (!item)
    {
        item = new QTableWidgetItem();
        table->setItem(row, column, item);
    }
    if (item->text() != text)
        item->setText(text);
    if (item->toolTip() != tooltip)
        item->setToolTip(tooltip);
}

/// "LD B,B" of an opcode marker (the core's name carries the code too)
QString MarkerName(uint8_t opcode)
{
    static const char* registers = "BCDEHL?A";
    const QChar reg = QLatin1Char(registers[opcode & 7]);
    return QStringLiteral("LD %1,%1").arg(reg);
}

const QChar kArrow(0x2192);

/// What each column means, on its header
void SetHeaderTips(QTableWidget* table, const QStringList& tips)
{
    for (int c = 0; c < table->columnCount() && c < tips.size(); c++)
        if (QTableWidgetItem* item = table->horizontalHeaderItem(c))
            item->setToolTip(tips[c]);
}

/// Widens the columns to the rows in sight, never narrower than the header, never past a cap, never back:
/// a width the user dragged stays. The last column also takes what is left, never less than its fit
void FitColumns(QTableWidget* table)
{
    const int cap = table->fontMetrics().horizontalAdvance(QStringLiteral("frame 000000 T 000000")) + 12;
    int last = table->columnCount() - 1;
    while (last > 0 && table->isColumnHidden(last))
        last--;
    // A column that was last (the stack hidden) carries the stretched width: it starts from its fit again
    const int wasLast = table->property("fitLast").isValid() ? table->property("fitLast").toInt() : last;
    table->setProperty("fitLast", last);
    for (int c = 0; c <= last; c++)
    {
        if (table->isColumnHidden(c))
            continue;
        // The stretched last column keeps its fit as the floor, not the stretched width
        const int had = c == last || c == wasLast ? 0 : table->columnWidth(c);
        table->resizeColumnToContents(c);  // the header and the rows in sight
        table->setColumnWidth(c, std::max(had, std::min(cap, table->columnWidth(c))));
    }
}

/// The feature's refusal or the timer's: the sentence the planes give
const char* const kFeatureOffHint =
    "Marker profiling is off. On times every pass between markers at full speed, net of the interrupts inside it: "
    "the opcode markers LD B,B / LD C,C and LD D,D / LD E,E where the machine allows them, and the address pairs you "
    "add. Off frees all of it";
}  // namespace

SectionTimerPane::SectionTimerPane(QWidget* parent) : QWidget(parent)
{
    setObjectName("sectionTimerPane");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(3);

    // The feature, the timer's verbs, its state
    auto* top = new QHBoxLayout();
    top->setContentsMargins(0, 0, 0, 0);
    _feature = new QCheckBox(tr("Profiling"), this);
    _feature->setObjectName("sectionTimerFeature");
    _feature->setToolTip(tr("The feature 'sectiontimer' (feature on every plane): on starts the timer with the default "
                            "markers; off stops it and frees its memory (sections, passes, statistics)"));
    connect(_feature, &QCheckBox::clicked, this,
            [this](bool on) { emit actionRequested(on ? QStringLiteral("feature_on") : QStringLiteral("feature_off")); });
    top->addWidget(_feature);
    addButton(top, QStringLiteral("start"), tr("Start"),
              tr("Start again with the pairs listed (and Stack words): the results start afresh"));
    addButton(top, QStringLiteral("stop"), tr("Stop"), tr("Stop timing; the results stay readable"));
    addButton(top, QStringLiteral("clear"), tr("Clear"), tr("Drop the results; a running timer goes on measuring"));
    top->addStretch(1);
    layout->addLayout(top);
    _status = new SectionTimerElidedLabel(this);
    _status->setObjectName("sectionTimerStatus");
    layout->addWidget(_status);

    // The opcode markers: on or why not
    auto* opcodes = new QHBoxLayout();
    opcodes->setContentsMargins(0, 0, 0, 0);
    _opcodes = new QCheckBox(tr("Opcode markers"), this);
    _opcodes->setObjectName("sectionTimerOpcodes");
    _opcodes->setToolTip(tr("LD r,r of one register as markers in your own code (no-ops): off drops their pairs and "
                            "results, on brings the same pairs back"));
    connect(_opcodes, &QCheckBox::clicked, this,
            [this](bool on) { emit actionRequested(on ? QStringLiteral("opcodes_on") : QStringLiteral("opcodes_off")); });
    opcodes->addWidget(_opcodes);
    _stack = new QCheckBox(tr("Stack words"), this);
    _stack->setObjectName("sectionTimerStack");
    _stack->setToolTip(tr("Each pass keeps the 8 stack words at its start marker (the first is the routine's return "
                          "address when it was called). Taken at the next Start"));
    connect(_stack, &QCheckBox::clicked, this, [this]() { _stackTouched = true; });
    opcodes->addWidget(_stack);
    opcodes->addStretch(1);
    layout->addLayout(opcodes);
    _opcodeLine = new SectionTimerElidedLabel(this);
    _opcodeLine->setObjectName("sectionTimerOpcodeText");
    layout->addWidget(_opcodeLine);

    // The pairs: Add / Edit / Delete, the inline editor, the core's refusal
    auto* edits = new QHBoxLayout();
    edits->setContentsMargins(0, 0, 0, 0);
    QToolButton* add = addButton(edits, QStringLiteral("add"), tr("Add"), tr("A new marker pair"));
    QToolButton* edit = addButton(edits, QStringLiteral("edit"), tr("Edit"), tr("Change the selected pair (its results restart)"));
    addButton(edits, QStringLiteral("remove"), tr("Delete"), tr("Remove the selected pair and its results"));
    disconnect(add, nullptr, this, nullptr);
    disconnect(edit, nullptr, this, nullptr);
    connect(add, &QToolButton::clicked, this, &SectionTimerPane::beginAdd);
    connect(edit, &QToolButton::clicked, this, [this]() { beginEdit(_sections->currentRow()); });
    edits->addStretch(1);
    layout->addLayout(edits);

    _editor = new QWidget(this);
    _editor->setObjectName("sectionTimerEditor");
    // Two rows (kind and pair, then Apply / Cancel): one row of all four would be the pane's widest and widen the
    // side zone while the editor is open
    auto* editorRows = new QVBoxLayout(_editor);
    editorRows->setContentsMargins(0, 0, 0, 0);
    editorRows->setSpacing(2);
    auto* editor = new QHBoxLayout();
    editor->setContentsMargins(0, 0, 0, 0);
    editor->setSpacing(2);
    editorRows->addLayout(editor);
    auto* editorButtons = new QHBoxLayout();
    editorButtons->setContentsMargins(0, 0, 0, 0);
    editorButtons->setSpacing(2);
    editorRows->addLayout(editorButtons);
    _kind = new QComboBox(_editor);
    _kind->addItem(tr("Address"), QStringLiteral("address"));
    _kind->addItem(tr("Opcode"), QStringLiteral("opcode"));
    _kind->setToolTip(tr("Address: an entry and its exits (labels or numbers). Opcode: an LD r,r opens, another closes"));
    editor->addWidget(_kind);
    _pair = new QLineEdit(_editor);
    _pair->setObjectName("sectionTimerPair");
    _pair->setMinimumWidth(40);
    _pair->setToolTip(tr("Address: name=ENTRY:EXIT[,EXIT] (labels or #8000, $8000, 0x8000, 32768) or a label NAME "
                         "with a NAME.End. Opcode: name=START:END (#40 #49 #52 #5B #64 #6D #7F or b c d e h l a)"));
    connect(_pair, &QLineEdit::returnPressed, this, [this]() { emit actionRequested(QStringLiteral("apply")); });
    editor->addWidget(_pair, 1);
    addButton(editorButtons, QStringLiteral("apply"), tr("Apply"), tr("Add the pair, or change the one edited"));
    QToolButton* cancel = addButton(editorButtons, QStringLiteral("cancel"), tr("Cancel"), tr("Close the editor"));
    editorButtons->addStretch(1);
    disconnect(cancel, nullptr, this, nullptr);
    connect(cancel, &QToolButton::clicked, this, &SectionTimerPane::cancelEdit);
    connect(_kind, &QComboBox::currentIndexChanged, this, [this]() {
        _pair->setPlaceholderText(_kind->currentData().toString() == QLatin1String("opcode") ? tr("name=#64:#6D")
                                                                                              : tr("name=#8000:#8010"));
    });
    _pair->setPlaceholderText(tr("name=#8000:#8010"));
    _editor->setVisible(false);
    layout->addWidget(_editor);

    _error = new QLabel(this);
    _error->setObjectName("sectionTimerError");
    _error->setWordWrap(true);
    _error->setMinimumWidth(1);  // a long refusal wraps; it never asks for the zone's width
    _error->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _error->setStyleSheet(QStringLiteral("color: #c0392b;"));
    _error->setVisible(false);
    layout->addWidget(_error);

    auto* split = new QSplitter(Qt::Vertical, this);
    split->setChildrenCollapsible(false);
    auto* legend = new SectionTimerElidedLabel(this);
    legend->setObjectName("sectionTimerLegend");
    legend->setFullText(tr("T = T-states from the start marker to the end marker · no INT = without the interrupt "
                           "handlers that ran in between"));
    layout->addWidget(legend);
    _sections = makeTable({tr("Section"), tr("Markers"), tr("Passes"), tr("Min T"), tr("Avg T"), tr("Max T"),
                           tr("Avg no INT"), tr("With INT"), tr("Last T"), tr("Longest at")});
    SetHeaderTips(_sections, {tr("The pair's name (the planes address it by this name)"),
                              tr("Start marker %1 end marker: an LD r,r opcode or an address").arg(kArrow),
                              tr("Passes timed: the start marker, then the end marker"),
                              tr("Shortest pass, T-states from start to end"),
                              tr("Average pass, T-states from start to end"),
                              tr("Longest pass, T-states from start to end"),
                              tr("Average pass without the interrupt handlers that ran inside it"),
                              tr("Passes an interrupt ran inside"),
                              tr("The newest pass, T-states"),
                              tr("Frame and T-state in the frame where the longest pass started")});
    _sections->setObjectName("sectionTimerSections");
    _sections->setSelectionMode(QAbstractItemView::SingleSelection);
    _sections->setContextMenuPolicy(Qt::CustomContextMenu);
    _sections->setToolTip(tr("T-states per pass from the start marker to the end marker. Double click: the code where "
                             "its passes start; right click: the longest pass in time (TTD)"));
    connect(_sections, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { pickRow(row, false); });
    connect(_sections, &QTableWidget::customContextMenuRequested, this, &SectionTimerPane::showSectionMenu);
    split->addWidget(_sections);

    auto* passesHolder = new QWidget(split);
    auto* passesLayout = new QVBoxLayout(passesHolder);
    passesLayout->setContentsMargins(0, 0, 0, 0);
    passesLayout->setSpacing(1);
    auto* passesTop = new QHBoxLayout();
    passesTop->setContentsMargins(0, 0, 0, 0);
    _passesLine = new SectionTimerElidedLabel(passesHolder);
    _passesLine->setObjectName("sectionTimerPassesLine");
    passesTop->addWidget(_passesLine, 1);
    _newest = new QToolButton(passesHolder);
    _newest->setText(tr("Newest"));
    _newest->setToolTip(tr("Follow the newest passes again"));
    _newest->setVisible(false);
    connect(_newest, &QToolButton::clicked, this, [this]() {
        followNewest();
        emit refreshRequested();
    });
    passesTop->addWidget(_newest);
    passesLayout->addLayout(passesTop);
    _passes = makeTable({tr("#"), tr("Section"), tr("Frame"), tr("At T"), tr("At PC"), tr("T"), tr("T no INT"), tr("INT"),
                         tr("SP"), tr("Stack top")});
    SetHeaderTips(_passes, {tr("Pass number since the start"), tr("The pair timed"),
                            tr("Frame the pass started in"), tr("T-state in that frame where the pass started"),
                            tr("Address of the start marker the pass began at"),
                            tr("T-states from the start marker to the end marker"),
                            tr("The same without the interrupt handlers that ran inside"),
                            tr("Interrupts that ran inside the pass"), tr("SP at the start marker"),
                            tr("The word at SP (the return address when the code was called); all 8 words in the "
                               "tooltip")});
    _passes->setObjectName("sectionTimerPasses");
    _passes->setToolTip(tr("The passes kept (a ring of the last ones), oldest at the top: scroll to the top for the "
                           "page before. Double click: the machine at the moment the pass started (TTD recording), "
                           "else the code at its start marker"));
    _passes->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(_passes, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { pickRow(row, true); });
    connect(_passes, &QTableWidget::customContextMenuRequested, this, &SectionTimerPane::showPassMenu);
    connect(_passes->verticalScrollBar(), &QScrollBar::valueChanged, this, &SectionTimerPane::onPassesScrolled);
    passesLayout->addWidget(_passes, 1);
    split->addWidget(passesHolder);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 2);
    layout->addWidget(split, 1);

    // The core's word that the timer changed (started, stopped, cleared, markers, a break): read again. The event
    // comes on the message center's thread: the read is the owner's, on this one
    _observer = MessageCenter::DefaultMessageCenter().AddObserver(NC_SECTION_TIMER, [this](int, Message*) {
        QMetaObject::invokeMethod(this, [this]() { emit refreshRequested(); }, Qt::QueuedConnection);
    });

    _feature->setChecked(false);
    _status->setFullText(tr(kFeatureOffHint));
}

SectionTimerPane::~SectionTimerPane()
{
    MessageCenter::DefaultMessageCenter().RemoveObserverById(NC_SECTION_TIMER, _observer);
}

QToolButton* SectionTimerPane::addButton(QBoxLayout* row, const QString& action, const QString& text, const QString& tooltip)
{
    auto* b = new QToolButton(this);
    b->setObjectName(QStringLiteral("sectionTimer:") + action);
    b->setText(text);
    b->setToolTip(tooltip);
    connect(b, &QToolButton::clicked, this, [this, action]() { emit actionRequested(action); });
    row->addWidget(b);
    _buttons.emplace_back(action, b);
    return b;
}

QToolButton* SectionTimerPane::button(const QString& action) const
{
    for (const auto& [name, b] : _buttons)
        if (name == action)
            return b;
    return nullptr;
}

QTableWidget* SectionTimerPane::makeTable(const QStringList& columns)
{
    auto* table = new QTableWidget(0, static_cast<int>(columns.size()), this);
    table->setHorizontalHeaderLabels(columns);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 4);
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setWordWrap(false);
    table->setTextElideMode(Qt::ElideRight);
    for (int i = 0; i < static_cast<int>(columns.size()); i++)
        table->setColumnWidth(i, table->horizontalHeader()->sectionSizeHint(i));
    return table;
}

QString SectionTimerPane::statusText() const
{
    return _status->fullText();
}

QString SectionTimerPane::opcodeText() const
{
    return _opcodeLine->fullText();
}

QString SectionTimerPane::errorText() const
{
    return _error->isVisibleTo(this) ? _error->text() : QString();
}

QString SectionTimerPane::passesCaption() const
{
    return _passesLine->fullText();
}

QString SectionTimerPane::Cell(const QTableWidget* table, int row, const QString& column)
{
    for (int c = 0; c < table->columnCount(); c++)
        if (table->horizontalHeaderItem(c) && table->horizontalHeaderItem(c)->text() == column)
            return table->item(row, c) ? table->item(row, c)->text() : QString();
    return QString();
}

void SectionTimerPane::reset()
{
    _emulatorId.clear();
    _sectionRows.clear();
    _rows.clear();
    _firstAbs = 0;
    _lastTotal = 0;
    _following = true;
    _wantOlder = false;
    _stackTouched = false;
    _sections->setRowCount(0);
    cancelEdit();
    showError(QString());
    showPasses();
    updateCodeNotes();
}

void SectionTimerPane::requestOlder()
{
    if (_rows.empty() || _wantOlder)
        return;
    _following = false;
    _wantOlder = true;
    _newest->setVisible(true);
}

void SectionTimerPane::followNewest()
{
    _following = true;
    _wantOlder = false;
    _newest->setVisible(false);
}

void SectionTimerPane::onPassesScrolled(int value)
{
    if (_filling)
        return;
    QScrollBar* bar = _passes->verticalScrollBar();
    if (value <= bar->minimum() && bar->maximum() > bar->minimum())
    {
        // At the top: the page before, at the next read (one page a read)
        requestOlder();
        if (_wantOlder)
            emit refreshRequested();
    }
    else if (value < bar->maximum() && _following)
    {
        // Scrolled up: the rows stay where they are until Newest
        _following = false;
        _newest->setVisible(true);
    }
}

void SectionTimerPane::refresh(EmulatorContext* context, bool live)
{
    (void)live;
    _reads++;
    _lastPage = 0;
    SectionTimerAnalyzer* timer = context ? SectionTimerAnalyzer::Find(context) : nullptr;
    const std::string id = context && context->pEmulator ? context->pEmulator->GetId() : std::string();
    if (id != _emulatorId)
    {
        reset();
        _emulatorId = id;
    }
    if (!timer)
    {
        _status->setFullText(tr("No machine, or it has no section timer"));
        _opcodeLine->setFullText(QString());
        for (const auto& [name, b] : _buttons)
            b->setEnabled(false);
        _feature->setEnabled(false);
        _opcodes->setEnabled(false);
        return;
    }

    // The statistics and the counters: no pass copied
    const SectionTimerAnalyzer::Result head = timer->GetResult(0, 0);
    _featureOn = head.feature;
    _hasStack = head.stack;
    _capacity = head.capacity;
    {
        const QSignalBlocker b1(_feature);
        const QSignalBlocker b2(_opcodes);
        const QSignalBlocker b3(_stack);
        _feature->setEnabled(true);
        _feature->setChecked(head.feature);
        _opcodes->setChecked(head.opcodeMarkers.enabled);
        _opcodes->setEnabled(head.feature && head.opcodeMarkers.allowed);
        if (!_stackTouched)
            _stack->setChecked(head.stack);
        _stack->setEnabled(head.feature);
    }
    const QString reason = QString::fromStdString(head.opcodeMarkers.reason);
    _opcodes->setToolTip(head.opcodeMarkers.allowed
                             ? tr("LD r,r of one register as markers in your own code (no-ops): off drops their pairs "
                                  "and results, on brings the same pairs back")
                             : tr("Not on this machine: %1").arg(reason));
    // On: the pairs in short ("op1 LD B,B → LD C,C"), the core's sentence in the tooltip; off: the sentence and why
    const QString markersText = QString::fromStdString(head.opcodeMarkers.text);
    if (head.opcodeMarkers.enabled && !head.opcodeMarkers.pairs.empty())
    {
        QStringList pairs;
        for (const SectionTimerAnalyzer::OpcodePair& op : head.opcodeMarkers.pairs)
            pairs << QStringLiteral("%1 %2 %3 %4")
                         .arg(QString::fromStdString(op.name), MarkerName(op.start), kArrow, MarkerName(op.end));
        _opcodeLine->setFullText(tr("opcode markers on: %1").arg(pairs.join(QStringLiteral(" · "))), markersText);
    }
    else
        _opcodeLine->setFullText(markersText);
    for (const auto& [name, b] : _buttons)
    {
        bool on = head.feature;
        if (name == QLatin1String("stop"))
            on = head.active;
        else if (name == QLatin1String("clear"))
            on = head.feature || head.passesTotal > 0;
        else if (name == QLatin1String("edit") || name == QLatin1String("remove"))
            on = head.feature && !head.sections.empty();
        b->setEnabled(on);
    }

    if (!head.feature)
        _status->setFullText(tr(kFeatureOffHint));
    else
    {
        QString text = head.active ? tr("Running") : tr("Stopped");
        text += tr(" · %1 pair(s) · %2 passes").arg(head.sections.size()).arg(head.passesTotal);
        if (head.overwritten > 0)
            text += tr(" (the last %1 kept, a ring of %2)").arg(head.passesKept).arg(head.capacity);
        text += tr(" · %1 marker hits").arg(head.hits);
        if (head.orphans || head.dropped || head.open)
            text += tr(" · unpaired: %1 exits with no entry, %2 left without their exit, %3 open now")
                        .arg(head.orphans)
                        .arg(head.dropped)
                        .arg(head.open);
        if (head.stack)
            text += tr(" · stack words");
        if (head.stop.hit)
            text += tr(" · stopped at %1").arg(QString::fromStdString(head.stop.condition));
        _status->setFullText(text);
    }

    // The sections: a row each, in the timer's order
    _sectionRows.clear();
    _sectionRows.reserve(head.sections.size());
    for (const SectionTimerAnalyzer::Section& s : head.sections)
    {
        SectionRow row;
        row.name = QString::fromStdString(s.name);
        row.text = QString::fromStdString(SectionTimerAnalyzer::PairText(s));
        row.opcode = s.kind == SectionTimerAnalyzer::Kind::Opcode;
        row.entry = row.opcode ? -1 : s.entry;
        row.exits = s.exits;
        const size_t index = _sectionRows.size();
        if (index < head.stats.size())
        {
            const SectionTimerAnalyzer::Stats& st = head.stats[index];
            row.starts.assign(st.starts.begin(), st.starts.begin() + st.startCount);
            row.count = st.count;
            row.avg = st.count ? st.sum / st.count : 0;
            row.maxFrame = st.maxFrame;
            row.maxTinframe = st.maxTinframe;
            row.maxPc = st.maxPc;
        }
        if (row.starts.empty() && row.entry >= 0)
            row.starts.push_back(static_cast<uint16_t>(row.entry));
        _sectionRows.push_back(std::move(row));
    }
    updateCodeNotes();
    _sections->setRowCount(static_cast<int>(_sectionRows.size()));
    for (size_t i = 0; i < _sectionRows.size(); i++)
    {
        const SectionRow& s = _sectionRows[i];
        const SectionTimerAnalyzer::Stats st = i < head.stats.size() ? head.stats[i] : SectionTimerAnalyzer::Stats{};
        const int r = static_cast<int>(i);
        const QString kind =
            s.opcode ? tr("opcode pair %1 (%2 / %3)")
                           .arg(s.text, QString::fromStdString(SectionTimerAnalyzer::OpcodeName(head.sections[i].startOpcode)),
                                QString::fromStdString(SectionTimerAnalyzer::OpcodeName(head.sections[i].endOpcode)))
                     : tr("address pair %1").arg(s.text);
        Put(_sections, r, 0, s.name, kind);
        QString markers;
        if (s.opcode)
            markers = QStringLiteral("%1 %2 %3")
                          .arg(MarkerName(head.sections[i].startOpcode), kArrow, MarkerName(head.sections[i].endOpcode));
        else
        {
            QStringList exits;
            for (uint16_t x : s.exits)
                exits << Hex(x);
            markers = QStringLiteral("%1 %2 %3").arg(Hex(static_cast<uint32_t>(s.entry)), kArrow, exits.join(QStringLiteral(", ")));
        }
        Put(_sections, r, 1, markers, kind);
        Put(_sections, r, 2, QString::number(st.count));
        Put(_sections, r, 3, QString::number(st.min));
        Put(_sections, r, 4, QString::number(st.count ? st.sum / st.count : 0));
        Put(_sections, r, 5, QString::number(st.max));
        Put(_sections, r, 6, QString::number(st.count ? st.netSum / st.count : 0),
            tr("without the interrupts inside: min %1, max %2").arg(st.netMin).arg(st.netMax));
        Put(_sections, r, 7, QString::number(st.interrupted), tr("passes an interrupt ran inside"));
        Put(_sections, r, 8, QString::number(st.last));
        Put(_sections, r, 9, st.count ? tr("frame %1 T %2").arg(st.maxFrame).arg(st.maxT) : QString(),
            tr("where the longest pass started"));
    }
    FitColumns(_sections);

    // The passes: at most one page a refresh
    if (!head.feature || head.passesTotal < _lastTotal)
    {
        // Off, or cleared / started again: nothing of before stays
        _rows.clear();
        _firstAbs = 0;
        followNewest();
    }
    _lastTotal = head.passesTotal;
    auto toRows = [](const SectionTimerAnalyzer::Result& page) {
        std::deque<PassRow> out;
        for (size_t i = 0; i < page.passes.size(); i++)
        {
            const SectionTimerAnalyzer::Pass& p = page.passes[i];
            PassRow row;
            if (p.section < page.sections.size())
            {
                row.section = QString::fromStdString(page.sections[p.section].name);
                if (page.sections[p.section].kind == SectionTimerAnalyzer::Kind::Address)
                    row.entry = page.sections[p.section].entry;
            }
            row.frame = p.frame;
            row.t = p.t;
            row.gross = p.elapsed;
            row.net = p.net;
            row.interrupts = p.interrupts;
            row.sp = p.sp;
            row.pc = p.pc;
            row.tinframe = p.tinframe;
            if (i < page.stacks.size())
            {
                row.hasStack = true;
                row.stack = page.stacks[i];
            }
            out.push_back(row);
        }
        return out;
    };
    const uint64_t over = head.overwritten;
    if (head.feature && _wantOlder)
    {
        _wantOlder = false;
        if (!_rows.empty() && _firstAbs > over)
        {
            const uint64_t end = _firstAbs - over;  // the offset of the oldest row shown
            const uint64_t start = end > kPageRows ? end - kPageRows : 0;
            const SectionTimerAnalyzer::Result page = timer->GetResult(static_cast<size_t>(start), static_cast<size_t>(end - start), false);
            _lastPage = page.passes.size();
            std::deque<PassRow> older = toRows(page);
            // Only the ones before the oldest shown (the ring may have turned meanwhile)
            while (!older.empty() && page.first + older.size() > _firstAbs)
                older.pop_back();
            const uint64_t added = older.size();
            for (auto it = older.rbegin(); it != older.rend(); ++it)
                _rows.push_front(*it);
            _firstAbs -= added;
            while (_rows.size() > kMaxRows)
                _rows.pop_back();
            showPasses();
            // The row that was at the top stays in sight
            _filling = true;
            if (added > 0)
                _passes->scrollToItem(_passes->item(static_cast<int>(std::min<uint64_t>(added, _rows.size() - 1)), 0),
                                      QAbstractItemView::PositionAtTop);
            _filling = false;
            return;
        }
    }
    if (head.feature && _following)
    {
        const size_t start = head.passesKept > kPageRows ? static_cast<size_t>(head.passesKept - kPageRows) : 0;
        if (head.passesTotal > 0 && (_rows.empty() || head.passesTotal != _firstAbs + _rows.size() ||
                                     _rows.size() < std::min<uint64_t>(kPageRows, head.passesKept)))
        {
            const SectionTimerAnalyzer::Result page = timer->GetResult(start, kPageRows, false);
            _lastPage = page.passes.size();
            _rows = toRows(page);
            _firstAbs = page.first;
        }
    }
    showPasses();
}

void SectionTimerPane::showPasses()
{
    _filling = true;
    _passes->setColumnHidden(9, !_hasStack);
    _passes->setRowCount(static_cast<int>(_rows.size()));
    for (size_t i = 0; i < _rows.size(); i++)
    {
        const PassRow& p = _rows[i];
        const int r = static_cast<int>(i);
        Put(_passes, r, 0, QString::number(_firstAbs + i));
        Put(_passes, r, 1, p.section, p.entry >= 0 ? tr("entry %1").arg(Hex(static_cast<uint32_t>(p.entry))) : tr("opcode pair"));
        Put(_passes, r, 2, QString::number(p.frame));
        Put(_passes, r, 3, QString::number(p.t));
        Put(_passes, r, 4, Hex(p.pc));
        Put(_passes, r, 5, QString::number(p.gross));
        Put(_passes, r, 6, QString::number(p.net));
        Put(_passes, r, 7, QString::number(p.interrupts));
        Put(_passes, r, 8, Hex(p.sp));
        QString top, stack;
        if (p.hasStack)
        {
            QStringList words;
            for (uint16_t w : p.stack)
                words << Hex(w);
            top = words.value(0);
            stack = tr("stack at the start marker: %1").arg(words.join(QLatin1Char(' ')));
        }
        Put(_passes, r, 9, top, stack);
    }
    FitColumns(_passes);
    if (_following && !_rows.empty())
        _passes->scrollToBottom();
    _filling = false;

    if (!_featureOn)
        _passesLine->setFullText(QString());
    else if (_rows.empty())
        _passesLine->setFullText(_lastTotal ? tr("Passes: none kept in sight") : tr("Passes: none yet"));
    else
        _passesLine->setFullText(tr("Passes %1..%2 of %3%4")
                                     .arg(_firstAbs)
                                     .arg(_firstAbs + _rows.size() - 1)
                                     .arg(_lastTotal)
                                     .arg(_following ? tr(", following the newest") : tr(", held (Newest follows again)")));
}

void SectionTimerPane::showError(const QString& text)
{
    _error->setText(text);
    _error->setVisible(!text.isEmpty());
}

void SectionTimerPane::beginAdd()
{
    _editName.clear();
    _kind->setEnabled(true);
    _pair->clear();
    _editor->setVisible(true);
    showError(QString());
    _pair->setFocus();
}

bool SectionTimerPane::beginEdit(int row)
{
    if (row < 0 || static_cast<size_t>(row) >= _sectionRows.size())
        return false;
    const SectionRow& s = _sectionRows[static_cast<size_t>(row)];
    _editName = s.name;
    _kind->setCurrentIndex(s.opcode ? 1 : 0);
    _kind->setEnabled(false);  // an update keeps the kind
    _pair->setText(s.text);
    _editor->setVisible(true);
    showError(QString());
    _pair->setFocus();
    return true;
}

void SectionTimerPane::cancelEdit()
{
    _editName.clear();
    _editor->setVisible(false);
    showError(QString());
}

bool SectionTimerPane::runAction(EmulatorContext* context, const QString& action, QString* error)
{
    SectionTimerAnalyzer* timer = context ? SectionTimerAnalyzer::Find(context) : nullptr;
    std::string why;
    bool ok = false;
    if (!timer)
        why = "no machine, or it has no section timer";
    else if (action == QLatin1String("feature_on") || action == QLatin1String("feature_off"))
    {
        const bool on = action == QLatin1String("feature_on");
        FeatureManager* features = context->pFeatureManager;
        if (!features)
            why = "the machine has no feature manager";
        else if (!(ok = features->setFeature(Features::kSectionTimer, on)))
            why = features->refusalReason(Features::kSectionTimer, on);
    }
    else if (action == QLatin1String("start"))
    {
        // Again with the pairs listed now (both kinds), the stack choice and the ring's size
        const SectionTimerAnalyzer::Result now = timer->GetResult(0, 0);
        SectionTimerAnalyzer::Spec spec;
        bool opcodePairs = false;
        for (const SectionTimerAnalyzer::Section& s : now.sections)
        {
            if (s.kind == SectionTimerAnalyzer::Kind::Opcode)
            {
                spec.opcodePairs.push_back(SectionTimerAnalyzer::PairText(s));
                opcodePairs = true;
            }
            else
                spec.sections.push_back(SectionTimerAnalyzer::PairText(s));
        }
        spec.opcodes = opcodePairs ? SectionTimerAnalyzer::Opcodes::On
                       : now.opcodeMarkers.allowed ? SectionTimerAnalyzer::Opcodes::Off
                                                   : SectionTimerAnalyzer::Opcodes::Default;
        spec.stack = _stack->isChecked();
        if (now.capacity > 0)
            spec.capacity = now.capacity;
        ok = timer->Start(spec, why);
        if (ok)
            _stackTouched = false;
    }
    else if (action == QLatin1String("stop"))
    {
        timer->Stop();
        ok = true;
    }
    else if (action == QLatin1String("clear"))
    {
        timer->Clear();
        ok = true;
    }
    else if (action == QLatin1String("opcodes_on") || action == QLatin1String("opcodes_off"))
        ok = timer->SetOpcodeMarkers(action == QLatin1String("opcodes_on"), why);
    else if (action == QLatin1String("apply"))
    {
        const std::string text = _pair->text().trimmed().toStdString();
        if (text.empty())
            why = "give the pair: name=ENTRY:EXIT[,EXIT] (address) or name=START:END (opcode)";
        else if (_editName.isEmpty())
            ok = timer->AddPair(_kind->currentData().toString() == QLatin1String("opcode") ? SectionTimerAnalyzer::Kind::Opcode
                                                                                              : SectionTimerAnalyzer::Kind::Address,
                                text, why);
        else
            ok = timer->UpdatePair(_editName.toStdString(), text, why);
        if (ok)
        {
            _editName.clear();
            _editor->setVisible(false);
        }
    }
    else if (action == QLatin1String("remove"))
    {
        const int row = _sections->currentRow();
        if (row < 0 || static_cast<size_t>(row) >= _sectionRows.size())
            why = "select the pair to delete";
        else
            ok = timer->RemovePair(_sectionRows[static_cast<size_t>(row)].name.toStdString(), why);
    }
    else
        why = "unknown action " + action.toStdString();

    const QString message = QString::fromStdString(why);
    showError(ok ? QString() : (message.isEmpty() ? tr("Refused") : message));
    if (error)
        *error = ok ? QString() : message;
    return ok;
}

void SectionTimerPane::pickRow(int row, bool pass)
{
    if (pass && row >= 0 && static_cast<size_t>(row) < _rows.size())
    {
        const PassRow& p = _rows[static_cast<size_t>(row)];
        emit passPicked(p.frame, p.tinframe, p.pc);
    }
    else if (!pass && row >= 0 && static_cast<size_t>(row) < _sectionRows.size())
    {
        const SectionRow& s = _sectionRows[static_cast<size_t>(row)];
        if (!s.starts.empty())
            emit addressPicked(s.starts.front());
    }
}

void SectionTimerPane::showPassMenu(const QPoint& at)
{
    const int row = _passes->rowAt(at.y());
    if (row < 0 || static_cast<size_t>(row) >= _rows.size())
        return;
    _passes->selectRow(row);
    const PassRow p = _rows[static_cast<size_t>(row)];
    QMenu menu(this);
    menu.addAction(tr("Go to this moment (TTD): frame %1, T %2").arg(p.frame).arg(p.t), this,
                   [this, p]() { emit passPicked(p.frame, p.tinframe, p.pc); });
    menu.addAction(tr("Go to the start marker %1").arg(Hex(p.pc)), this, [this, p]() { emit addressPicked(p.pc); });
    menu.exec(_passes->viewport()->mapToGlobal(at));
}

void SectionTimerPane::updateCodeNotes()
{
    QMap<uint16_t, QString> notes;
    if (_featureOn)
        for (const SectionRow& s : _sectionRows)
        {
            if (s.count == 0)
                continue;
            const QString note = tr("%1: start, avg %2 T").arg(s.name).arg(s.avg);
            for (const uint16_t at : s.starts)
            {
                QString& text = notes[at];
                text = text.isEmpty() ? note : text + QStringLiteral(", ") + note;
            }
        }
    if (notes == _codeNotes)
        return;
    _codeNotes = std::move(notes);
    emit codeNotesChanged();
}

void SectionTimerPane::showSectionMenu(const QPoint& at)
{
    const int row = _sections->rowAt(at.y());
    if (row < 0 || static_cast<size_t>(row) >= _sectionRows.size())
        return;
    _sections->selectRow(row);
    const SectionRow& s = _sectionRows[static_cast<size_t>(row)];
    QMenu menu(this);
    if (s.count)
    {
        const SectionRow longest = s;
        menu.addAction(tr("Go to the longest pass (TTD): frame %1").arg(s.maxFrame), this, [this, longest]() {
            emit passPicked(longest.maxFrame, longest.maxTinframe, longest.maxPc);
        });
        if (s.entry < 0)
            for (const uint16_t start : s.starts)
                menu.addAction(tr("Go to start %1").arg(Hex(start)), this, [this, start]() { emit addressPicked(start); });
        menu.addSeparator();
    }
    if (s.entry >= 0)
    {
        const uint16_t entry = static_cast<uint16_t>(s.entry);
        menu.addAction(tr("Go to entry %1").arg(Hex(entry)), this, [this, entry]() { emit addressPicked(entry); });
        for (uint16_t exit : s.exits)
            menu.addAction(tr("Go to exit %1").arg(Hex(exit)), this, [this, exit]() { emit addressPicked(exit); });
        menu.addSeparator();
    }
    menu.addAction(tr("Edit"), this, [this, row]() { beginEdit(row); });
    menu.addAction(tr("Delete"), this, [this]() { emit actionRequested(QStringLiteral("remove")); });
    menu.exec(_sections->viewport()->mapToGlobal(at));
}

#include "moc_sectiontimerpane.cpp"
