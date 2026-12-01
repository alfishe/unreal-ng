#include "sectiontimer.h"
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdio>
#include "addressmenu.h"
#include "debugstyle.h"

//One line that never asks for its width: drawn elided, the whole text in its tooltip (a long state or explanation
//never widens the side tabs)
class SectionTimerLine : public QLabel
{
public:
    explicit SectionTimerLine(QWidget * parent) : QLabel(parent) {}
    void set_text(const QString &text, const QString &tooltip = QString())
    {
        const QString &tip = tooltip.isEmpty() ? text : tooltip;
        if (toolTip() != tip) setToolTip(tip);
        if (text == m_full) return;
        m_full = text;
        update();
    }
    const QString &full_text() const { return m_full; }
    QSize minimumSizeHint() const override { return QSize(0, fontMetrics().height() + 2); }
    QSize sizeHint() const override { return QSize(std::min(fontMetrics().horizontalAdvance(m_full), 160), fontMetrics().height() + 2); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setPen(palette().color(foregroundRole()));
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(m_full, Qt::ElideRight, width()));
    }

private:
    QString m_full;
};

namespace
{
const QChar kArrow(0x2192);

//"LD B,B" of an opcode marker (the core's name carries the code too)
QString marker_name(unsigned int opcode)
{
    static const char * registers = "BCDEHL?A";
    return QStringLiteral("LD %1,%1").arg(QLatin1Char(registers[opcode & 7]));
}

//What each column means, on its header
void set_header_tips(QTableWidget * table, const QStringList &tips)
{
    for (int c = 0; c < table->columnCount() && c < tips.size(); c++)
        if (QTableWidgetItem * item = table->horizontalHeaderItem(c)) item->setToolTip(tips[c]);
}

//Widens the columns to the rows in sight, never narrower than the header, never past a cap, never back:
//a width the user dragged stays. The last column also takes what is left, never less than its fit
void fit_columns(QTableWidget * table)
{
    const int cap = table->fontMetrics().horizontalAdvance(QStringLiteral("frame 000000 T 000000")) + 12;
    int last = table->columnCount() - 1;
    while (last > 0 && table->isColumnHidden(last)) last--;
    //A column that was last (the stack hidden) carries the stretched width: it starts from its fit again
    const int was_last = table->property("fit_last").isValid() ? table->property("fit_last").toInt() : last;
    table->setProperty("fit_last", last);
    for (int c = 0; c <= last; c++)
    {
        if (table->isColumnHidden(c)) continue;
        //The stretched last column keeps its fit as the floor, not the stretched width
        const int had = c == last || c == was_last ? 0 : table->columnWidth(c);
        table->resizeColumnToContents(c); //the header and the rows in sight
        table->setColumnWidth(c, std::max(had, std::min(cap, table->columnWidth(c))));
    }
}

QString hex4(unsigned int v)
{
    char b[8];
    std::snprintf(b, sizeof(b), "#%04X", v & 0xFFFF);
    return QString(b);
}

uint64_t num(const QJsonObject &o, const char * key)
{
    const qint64 v = o.value(key).toInteger();
    return v > 0 ? (uint64_t)v : 0;
}

void put(QTableWidget * t, int row, int column, const QString &text, const QString &tip = QString())
{
    QTableWidgetItem * item = t->item(row, column);
    if (item == nullptr) {
        item = new QTableWidgetItem();
        t->setItem(row, column, item);
    }
    if (item->text() != text) item->setText(text);
    if (item->toolTip() != tip) item->setToolTip(tip);
}

const char * const kOffHint =
    "Marker profiling is off. On times every pass between markers at full speed, net of the interrupts inside it: "
    "the opcode markers LD B,B / LD C,C and LD D,D / LD E,E where the machine allows them, and the address pairs you "
    "add. Off frees all of it";
const char * const kOpcodesTip =
    "LD r,r of one register as markers in your own code (no-ops): off drops their pairs and results, on brings the "
    "same pairs back";
}  // namespace

SectionTimerView::SectionTimerView(Emulator * e, QWidget *parent):
    QWidget(parent),
    e(e)
{
    setObjectName("sectiontimer");
    QVBoxLayout * layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    //The feature, the timer's verbs, its state
    QHBoxLayout * top = new QHBoxLayout();
    top->setContentsMargins(0, 0, 0, 0);
    m_feature = new QCheckBox(tr("Profiling"), this);
    m_feature->setObjectName("sectiontimer:feature");
    m_feature->setToolTip(tr("The feature 'sectiontimer': on starts the timer with the default markers; off stops it "
                             "and frees its memory (sections, passes, statistics)"));
    connect(m_feature, &QCheckBox::clicked, this, [this]() { act(m_feature->isChecked() ? "feature_on" : "feature_off"); });
    top->addWidget(m_feature);
    add_button(top, "start", tr("Start"), tr("Start again with the pairs listed (and Stack words): the results start afresh"));
    add_button(top, "stop", tr("Stop"), tr("Stop timing; the results stay readable"));
    add_button(top, "clear", tr("Clear"), tr("Drop the results; a running timer goes on measuring"));
    top->addStretch(1);
    layout->addLayout(top);
    m_status = new SectionTimerLine(this);
    m_status->setObjectName("sectiontimer:status");
    layout->addWidget(m_status);

    //The opcode markers: on, or why not here
    QHBoxLayout * opcodes = new QHBoxLayout();
    opcodes->setContentsMargins(0, 0, 0, 0);
    m_opcodes = new QCheckBox(tr("Opcode markers"), this);
    m_opcodes->setObjectName("sectiontimer:opcodes");
    m_opcodes->setToolTip(tr(kOpcodesTip));
    connect(m_opcodes, &QCheckBox::clicked, this, [this]() { act(m_opcodes->isChecked() ? "opcodes_on" : "opcodes_off"); });
    opcodes->addWidget(m_opcodes);
    m_stack = new QCheckBox(tr("Stack words"), this);
    m_stack->setObjectName("sectiontimer:stack");
    m_stack->setToolTip(tr("Each pass keeps the 8 stack words at its start marker (the first is the routine's return "
                           "address when it was called). Taken at the next Start"));
    connect(m_stack, &QCheckBox::clicked, this, [this]() { m_stack_touched = true; });
    opcodes->addWidget(m_stack);
    opcodes->addStretch(1);
    layout->addLayout(opcodes);
    m_opcode_line = new SectionTimerLine(this);
    m_opcode_line->setObjectName("sectiontimer:opcode-text");
    layout->addWidget(m_opcode_line);

    //The pairs: Add / Edit / Delete, the inline editor, the core's refusal
    QHBoxLayout * edits = new QHBoxLayout();
    edits->setContentsMargins(0, 0, 0, 0);
    QPushButton * add = add_button(edits, "add", tr("Add"), tr("A new marker pair"));
    QPushButton * edit = add_button(edits, "edit", tr("Edit"), tr("Change the selected pair (its results restart)"));
    add_button(edits, "remove", tr("Delete"), tr("Remove the selected pair and its results"));
    disconnect(add, nullptr, this, nullptr);
    disconnect(edit, nullptr, this, nullptr);
    connect(add, &QPushButton::clicked, this, &SectionTimerView::begin_add);
    connect(edit, &QPushButton::clicked, this, [this]() { begin_edit(m_sections->currentRow()); });
    edits->addStretch(1);
    layout->addLayout(edits);

    m_editor = new QWidget(this);
    m_editor->setObjectName("sectiontimer:editor");
    //Two rows (kind and pair, then Apply / Cancel): one row of all four would be the tab's widest and widen the side
    //tabs while the editor is open
    QVBoxLayout * editor_rows = new QVBoxLayout(m_editor);
    editor_rows->setContentsMargins(0, 0, 0, 0);
    editor_rows->setSpacing(2);
    QHBoxLayout * editor = new QHBoxLayout();
    editor->setContentsMargins(0, 0, 0, 0);
    editor->setSpacing(2);
    editor_rows->addLayout(editor);
    QHBoxLayout * editor_buttons = new QHBoxLayout();
    editor_buttons->setContentsMargins(0, 0, 0, 0);
    editor_buttons->setSpacing(2);
    editor_rows->addLayout(editor_buttons);
    m_kind = new QComboBox(m_editor);
    m_kind->setObjectName("sectiontimer:kind");
    m_kind->addItem(tr("Address"), QString("address"));
    m_kind->addItem(tr("Opcode"), QString("opcode"));
    m_kind->setToolTip(tr("Address: an entry and its exits (labels or numbers). Opcode: an LD r,r opens, another closes"));
    editor->addWidget(m_kind);
    m_pair = new QLineEdit(m_editor);
    m_pair->setObjectName("sectiontimer:pair");
    m_pair->setFont(dbg::font());
    m_pair->setMinimumWidth(40);
    m_pair->setToolTip(tr("Address: name=ENTRY:EXIT[,EXIT] (labels or #8000, $8000, 0x8000, 32768) or a label NAME "
                          "with a NAME.End. Opcode: name=START:END (#40 #49 #52 #5B #64 #6D #7F or b c d e h l a)"));
    m_pair->setPlaceholderText(tr("name=#8000:#8010"));
    connect(m_pair, &QLineEdit::returnPressed, this, [this]() { act("apply"); });
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this]() {
        m_pair->setPlaceholderText(m_kind->currentData().toString() == "opcode" ? tr("name=#64:#6D") : tr("name=#8000:#8010"));
    });
    editor->addWidget(m_pair, 1);
    m_editor->setVisible(false);
    layout->addWidget(m_editor);
    //Apply / Cancel in the editor's second row
    {
        add_button(editor_buttons, "apply", tr("Apply"), tr("Add the pair, or change the one edited"));
        QPushButton * cancel = add_button(editor_buttons, "cancel", tr("Cancel"), tr("Close the editor"));
        editor_buttons->addStretch(1);
        disconnect(cancel, nullptr, this, nullptr);
        connect(cancel, &QPushButton::clicked, this, &SectionTimerView::cancel_edit);
    }

    m_error = new QLabel(this);
    m_error->setObjectName("sectiontimer:error");
    m_error->setWordWrap(true);
    m_error->setMinimumWidth(1);  // a long refusal wraps: it never asks for the side tabs' width
    m_error->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_error->setStyleSheet("color: #c0392b;");
    m_error->hide();
    layout->addWidget(m_error);

    QSplitter * split = new QSplitter(Qt::Vertical, this);
    split->setObjectName("sectiontimer:split");
    split->setChildrenCollapsible(false);
    SectionTimerLine * legend = new SectionTimerLine(this);
    legend->setObjectName("sectiontimer:legend");
    legend->set_text(tr("T = T-states from the start marker to the end marker · no INT = without the interrupt "
                        "handlers that ran in between"));
    layout->addWidget(legend);
    m_sections = make_table("sectiontimer:sections", QStringList() << tr("Section") << tr("Markers") << tr("Passes") << tr("Min T")
                                                                    << tr("Avg T") << tr("Max T") << tr("Avg no INT")
                                                                    << tr("With INT") << tr("Last T") << tr("Longest at"));
    set_header_tips(m_sections, QStringList() << tr("The pair's name (the planes address it by this name)")
                                              << tr("Start marker %1 end marker: an LD r,r opcode or an address").arg(kArrow)
                                              << tr("Passes timed: the start marker, then the end marker")
                                              << tr("Shortest pass, T-states from start to end")
                                              << tr("Average pass, T-states from start to end")
                                              << tr("Longest pass, T-states from start to end")
                                              << tr("Average pass without the interrupt handlers that ran inside it")
                                              << tr("Passes an interrupt ran inside") << tr("The newest pass, T-states")
                                              << tr("Frame and T-state in the frame where the longest pass started"));
    m_sections->setSelectionMode(QAbstractItemView::SingleSelection);
    m_sections->setContextMenuPolicy(Qt::CustomContextMenu);
    m_sections->setToolTip(tr("T-states per pass from the start marker to the end marker. Double click: the code where "
                              "its passes start; right click: the longest pass in time (TTD)"));
    connect(m_sections, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { pick(row, false); });
    connect(m_sections, &QTableWidget::customContextMenuRequested, this, &SectionTimerView::section_menu);
    split->addWidget(m_sections);

    QWidget * holder = new QWidget(split);
    QVBoxLayout * holder_layout = new QVBoxLayout(holder);
    holder_layout->setContentsMargins(0, 0, 0, 0);
    holder_layout->setSpacing(1);
    QHBoxLayout * passes_top = new QHBoxLayout();
    passes_top->setContentsMargins(0, 0, 0, 0);
    m_passes_line = new SectionTimerLine(holder);
    m_passes_line->setObjectName("sectiontimer:passes-line");
    passes_top->addWidget(m_passes_line, 1);
    m_newest = new QPushButton(tr("Newest"), holder);
    m_newest->setObjectName("sectiontimer:newest");
    m_newest->setToolTip(tr("Follow the newest passes again"));
    m_newest->hide();
    connect(m_newest, &QPushButton::clicked, this, [this]() {
        follow_newest();
        refresh();
    });
    passes_top->addWidget(m_newest);
    holder_layout->addLayout(passes_top);
    m_passes = make_table("sectiontimer:passes", QStringList() << tr("#") << tr("Section") << tr("Frame") << tr("At T")
                                                                << tr("At PC") << tr("T") << tr("T no INT") << tr("INT")
                                                                << tr("SP") << tr("Stack top"));
    set_header_tips(m_passes, QStringList() << tr("Pass number since the start") << tr("The pair timed")
                                            << tr("Frame the pass started in") << tr("T-state in that frame where the pass started")
                                            << tr("Address of the start marker the pass began at")
                                            << tr("T-states from the start marker to the end marker")
                                            << tr("The same without the interrupt handlers that ran inside")
                                            << tr("Interrupts that ran inside the pass") << tr("SP at the start marker")
                                            << tr("The word at SP (the return address when the code was called); all 8 "
                                                  "words in the tooltip"));
    m_passes->setToolTip(tr("The passes kept (a ring of the last ones), oldest at the top: scroll to the top for the "
                            "page before. Double click: the machine at the moment the pass started (TTD recording), "
                            "else the code at its start marker"));
    m_passes->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_passes, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { pick(row, true); });
    connect(m_passes, &QTableWidget::customContextMenuRequested, this, &SectionTimerView::pass_menu);
    connect(m_passes->verticalScrollBar(), &QScrollBar::valueChanged, this, &SectionTimerView::on_scrolled);
    holder_layout->addWidget(m_passes, 1);
    split->addWidget(holder);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 2);
    layout->addWidget(split, 1);

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &SectionTimerView::on_timer);
    m_status->set_text(tr(kOffHint));
}

QPushButton * SectionTimerView::add_button(QBoxLayout * row, const char * action, const QString &text, const QString &tip)
{
    QPushButton * b = new QPushButton(text, this);
    b->setObjectName(QString("sectiontimer:") + action);
    b->setToolTip(tip);
    const std::string name = action;
    connect(b, &QPushButton::clicked, this, [this, name]() { act(name.c_str()); });
    row->addWidget(b);
    m_buttons.emplace_back(name, b);
    return b;
}

QPushButton * SectionTimerView::button(const char * action) const
{
    for (const auto &[name, b] : m_buttons)
        if (name == action) return b;
    return nullptr;
}

QTableWidget * SectionTimerView::make_table(const char * name, const QStringList &columns)
{
    QTableWidget * t = new QTableWidget(this);
    t->setObjectName(name);
    t->setFont(dbg::font());
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setWordWrap(false);
    t->setTextElideMode(Qt::ElideRight);
    t->verticalHeader()->hide();
    t->verticalHeader()->setDefaultSectionSize(dbg::row_height(t->fontMetrics()));
    t->setColumnCount(columns.size());
    t->setHorizontalHeaderLabels(columns);
    t->horizontalHeader()->setStretchLastSection(true);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    for (int i = 0; i < columns.size(); i++) t->setColumnWidth(i, t->horizontalHeader()->sectionSizeHint(i));
    if (QAbstractButton * corner = t->findChild<QAbstractButton *>()) corner->setProperty("dbg_mono", true);
    return t;
}

QString SectionTimerView::status_text() const { return m_status->full_text(); }
QString SectionTimerView::opcode_text() const { return m_opcode_line->full_text(); }
QString SectionTimerView::error_text() const { return m_error->isVisibleTo(this) ? m_error->text() : QString(); }
QString SectionTimerView::passes_caption() const { return m_passes_line->full_text(); }

QString SectionTimerView::cell(const QTableWidget * table, int row, const QString &column)
{
    for (int c = 0; c < table->columnCount(); c++)
        if (table->horizontalHeaderItem(c) != nullptr && table->horizontalHeaderItem(c)->text() == column)
            return table->item(row, c) != nullptr ? table->item(row, c)->text() : QString();
    return QString();
}

void SectionTimerView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    m_timer->start((int)std::max(200u, e->live_card_ms()));
}

void SectionTimerView::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    m_timer->stop();
}

//While in sight: the machine runs (the passes grow), or it is paused and the timer changed (a change of another
//client, a break condition); over the WebAPI no event says so: a cached read each tick. Not while minimized
void SectionTimerView::on_timer()
{
    if (!e->loaded || !e->debug_online() || window()->isMinimized()) return;
    const bool paused = e->debug_paused() && !e->debug_stepping();
    if (paused && e->section_timer_events() && e->section_timer_serial() == m_seen_serial && !m_ask.on && !m_want_older)
        return;
    refresh();
}

void SectionTimerView::request_older()
{
    if (m_rows.empty() || m_want_older) return;
    m_following = false;
    m_want_older = true;
    m_newest->show();
}

void SectionTimerView::follow_newest()
{
    m_following = true;
    m_want_older = false;
    if (m_ask.on && m_ask.older) m_ask = PageAsk();
    m_newest->hide();
}

void SectionTimerView::on_scrolled(int value)
{
    if (m_filling) return;
    QScrollBar * bar = m_passes->verticalScrollBar();
    if (value <= bar->minimum() && bar->maximum() > bar->minimum()) {
        //At the top: the page before, at this read (one page a read)
        const bool before = m_want_older;
        request_older();
        if (m_want_older && !before) refresh();
    } else if (value < bar->maximum() && m_following) {
        //Scrolled up: the rows stay where they are until Newest
        m_following = false;
        m_newest->show();
    }
}

void SectionTimerView::refresh()
{
    if (!e->loaded) return;
    m_reads++;
    m_last_page = 0;
    m_seen_serial = e->section_timer_serial();
    const Emulator::GsJson h = e->read_section_timer(0, 0);
    if (!h.ok) {
        if (h.busy && !m_head.isEmpty()) return;  // the last one stays until the answer comes
        m_status->set_text(QString::fromStdString(h.message));
        m_opcode_line->set_text(QString());
        for (const auto &[name, b] : m_buttons) b->setEnabled(name == "cancel");
        m_feature->setEnabled(false);
        m_opcodes->setEnabled(false);
        m_stack->setEnabled(false);
        return;
    }
    const QJsonObject head = QJsonDocument::fromJson(QByteArray::fromStdString(h.json)).object();
    show_head(head);

    //The passes: at most one page a refresh
    const uint64_t total = num(head, "passes_total");
    const uint64_t kept = num(head, "passes_kept");
    const uint64_t over = num(head, "passes_overwritten");
    if (!m_feature_on || total < m_last_total) {
        //Off, or cleared / started again: nothing of before stays
        m_rows.clear();
        m_first_abs = 0;
        m_ask = PageAsk();
        follow_newest();
    }
    m_last_total = total;
    PageAsk ask = m_ask;
    if (!ask.on && m_feature_on && m_want_older) {
        m_want_older = false;
        if (!m_rows.empty() && m_first_abs > over) {
            const uint64_t end = m_first_abs - over;  // the offset of the oldest row shown
            const uint64_t start = end > kPageRows ? end - kPageRows : 0;
            ask = PageAsk{true, true, start, (unsigned int)(end - start), m_first_abs};
        }
    }
    if (!ask.on && m_feature_on && m_following && total > 0 &&
        (m_rows.empty() || total != m_first_abs + m_rows.size() || m_rows.size() < std::min<uint64_t>(kPageRows, kept))) {
        ask = PageAsk{true, false, kept > kPageRows ? kept - kPageRows : 0, kPageRows, 0};
    }
    if (ask.on) {
        const Emulator::GsJson p = e->read_section_timer(ask.offset, ask.limit);
        if (p.busy) {
            m_ask = ask;  // the same read again next time, until it is answered
        } else {
            m_ask = PageAsk();
            if (p.ok) {
                take_page(QJsonDocument::fromJson(QByteArray::fromStdString(p.json)).object(), ask);
                return;
            }
        }
    }
    show_passes();
}

void SectionTimerView::show_head(const QJsonObject &head)
{
    m_head = head;
    m_feature_on = head.value("feature").toBool();
    m_has_stack = head.value("stack").toBool();
    const bool active = head.value("active").toBool();
    const QJsonObject markers = head.value("opcode_markers").toObject();
    const bool allowed = markers.value("allowed").toBool();
    const QJsonArray sections = head.value("sections").toArray();
    const uint64_t total = num(head, "passes_total");
    {
        const QSignalBlocker b1(m_feature);
        const QSignalBlocker b2(m_opcodes);
        const QSignalBlocker b3(m_stack);
        m_feature->setEnabled(true);
        m_feature->setChecked(m_feature_on);
        m_opcodes->setChecked(markers.value("enabled").toBool());
        m_opcodes->setEnabled(m_feature_on && allowed);
        if (!m_stack_touched) m_stack->setChecked(m_has_stack);
        m_stack->setEnabled(m_feature_on);
    }
    m_opcodes->setToolTip(allowed ? tr(kOpcodesTip) : tr("Not on this machine: %1").arg(markers.value("reason").toString()));
    //On: the pairs in short ("op1 LD B,B → LD C,C"), the core's sentence in the tooltip; off: the sentence and why
    const QJsonArray marker_pairs = markers.value("pairs").toArray();
    if (markers.value("enabled").toBool() && !marker_pairs.isEmpty()) {
        QStringList pairs;
        for (const QJsonValue &v : marker_pairs) {
            const QJsonObject op = v.toObject();
            pairs << QStringLiteral("%1 %2 %3 %4").arg(op.value("name").toString(), marker_name((unsigned int)op.value("start").toInt()),
                                                       kArrow, marker_name((unsigned int)op.value("end").toInt()));
        }
        m_opcode_line->set_text(tr("opcode markers on: %1").arg(pairs.join(QStringLiteral(" · "))), markers.value("text").toString());
    } else {
        m_opcode_line->set_text(markers.value("text").toString());
    }
    for (const auto &[name, b] : m_buttons) {
        bool on = m_feature_on;
        if (name == "stop") on = active;
        else if (name == "clear") on = m_feature_on || total > 0;
        else if (name == "edit" || name == "remove") on = m_feature_on && !sections.isEmpty();
        else if (name == "cancel") on = true;
        b->setEnabled(on);
    }
    if (!m_feature_on) {
        m_status->set_text(tr(kOffHint));
    } else {
        QString text = active ? tr("Running") : tr("Stopped");
        text += tr(" · %1 pair(s) · %2 passes").arg(sections.size()).arg(total);
        if (num(head, "passes_overwritten") > 0)
            text += tr(" (the last %1 kept, a ring of %2)").arg(num(head, "passes_kept")).arg(num(head, "capacity"));
        text += tr(" · %1 marker hits").arg(num(head, "hits"));
        const uint64_t orphans = num(head, "orphan"), dropped = num(head, "dropped"), open = num(head, "open");
        if (orphans || dropped || open)
            text += tr(" · unpaired: %1 exits with no entry, %2 left without their exit, %3 open now").arg(orphans).arg(dropped).arg(open);
        if (m_has_stack) text += tr(" · stack words");
        const QJsonObject stop = head.value("stopped").toObject();
        if (!stop.isEmpty()) text += tr(" · stopped at %1").arg(stop.value("condition").toString());
        m_status->set_text(text);
    }

    //The sections: a row each, in the timer's order
    m_section_rows.clear();
    m_sections->setRowCount(sections.size());
    for (int i = 0; i < sections.size(); i++) {
        const QJsonObject s = sections[i].toObject();
        SectionRow row;
        row.name = s.value("name").toString();
        row.text = s.value("text").toString();
        row.opcode = s.value("kind").toString() == "opcode";
        if (!row.opcode) {
            row.entry = (int)num(s, "entry");
            for (const QJsonValue &x : s.value("exits").toArray()) row.exits.push_back((unsigned int)x.toInteger());
        }
        const QString kind = row.opcode ? tr("opcode pair %1 (%2 / %3)").arg(row.text, s.value("start").toString(), s.value("end").toString())
                                        : tr("address pair %1").arg(row.text);
        const uint64_t count = num(s, "count");
        put(m_sections, i, 0, row.name, kind);
        QString marker_text;
        if (row.opcode) {
            //The core names them "LD B,B (#40)": the short name here, the code is in the tooltip
            marker_text = QStringLiteral("%1 %2 %3").arg(s.value("start").toString().section(" (", 0, 0), kArrow,
                                                         s.value("end").toString().section(" (", 0, 0));
        } else {
            QStringList exits;
            for (unsigned int x : row.exits) exits << hex4(x);
            marker_text = QStringLiteral("%1 %2 %3").arg(hex4((unsigned int)row.entry), kArrow, exits.join(QStringLiteral(", ")));
        }
        put(m_sections, i, 1, marker_text, kind);
        put(m_sections, i, 2, QString::number(count));
        put(m_sections, i, 3, QString::number(num(s, "min")));
        put(m_sections, i, 4, QString::number(num(s, "avg")));
        put(m_sections, i, 5, QString::number(num(s, "max")));
        put(m_sections, i, 6, QString::number(num(s, "net_avg")),
            tr("without the interrupts inside: min %1, max %2").arg(num(s, "net_min")).arg(num(s, "net_max")));
        put(m_sections, i, 7, QString::number(num(s, "interrupted")), tr("passes an interrupt ran inside"));
        put(m_sections, i, 8, QString::number(num(s, "last")));
        put(m_sections, i, 9, count ? tr("frame %1 T %2").arg(num(s, "max_frame")).arg(num(s, "max_t")) : QString(),
            tr("where the longest pass started"));
        for (const QJsonValue &x : s.value("starts").toArray()) row.starts.push_back((unsigned int)x.toInteger());
        if (row.starts.empty() && row.entry >= 0) row.starts.push_back((unsigned int)row.entry);
        row.count = count;
        row.avg = num(s, "avg");
        row.max_frame = num(s, "max_frame");
        row.max_tinframe = (uint32_t)num(s, "max_tinframe");
        row.max_pc = (unsigned int)num(s, "max_pc");
        m_section_rows.push_back(std::move(row));
    }
    fit_columns(m_sections);
    update_code_notes();
}

void SectionTimerView::update_code_notes()
{
    QMap<unsigned int, QString> notes;
    if (m_feature_on)
        for (const SectionRow &s : m_section_rows) {
            if (s.count == 0) continue;
            const QString note = tr("%1: start, avg %2 T").arg(s.name).arg(s.avg);
            for (const unsigned int at : s.starts) {
                QString &text = notes[at];
                text = text.isEmpty() ? note : text + QStringLiteral(", ") + note;
            }
        }
    if (notes == m_code_notes) return;
    m_code_notes = std::move(notes);
    emit code_notes_changed();
}

void SectionTimerView::take_page(const QJsonObject &page, const PageAsk &ask)
{
    const QJsonArray passes = page.value("passes").toArray();
    const uint64_t first = num(page, "first");
    m_last_page = (unsigned int)passes.size();
    std::deque<PassRow> rows;
    for (const QJsonValue &v : passes) {
        const QJsonArray a = v.toArray();
        PassRow row;
        row.section = a.at(0).toString();
        for (const SectionRow &s : m_section_rows)
            if (s.name == row.section) row.entry = s.entry;
        row.frame = (uint64_t)a.at(1).toInteger();
        row.t = (uint32_t)a.at(2).toInteger();
        row.gross = (uint64_t)a.at(3).toInteger();
        row.net = (uint64_t)a.at(4).toInteger();
        row.interrupts = (uint32_t)a.at(5).toInteger();
        row.sp = (uint16_t)a.at(6).toInteger();
        row.pc = (unsigned int)a.at(7).toInteger();
        row.tinframe = (uint32_t)a.at(8).toInteger();
        if (a.size() > 9) {
            QStringList words;
            for (const QJsonValue &w : a.at(9).toArray()) words << hex4((unsigned int)w.toInteger());
            row.stack = words.join(' ');
        }
        rows.push_back(std::move(row));
    }
    if (ask.older) {
        //Only the ones before the oldest shown, and only if those rows are still the ones shown
        if (m_rows.empty() || ask.before != m_first_abs) {
            show_passes();
            return;
        }
        while (!rows.empty() && first + rows.size() > m_first_abs) rows.pop_back();
        const size_t added = rows.size();
        for (auto it = rows.rbegin(); it != rows.rend(); ++it) m_rows.push_front(*it);
        m_first_abs -= added;
        while (m_rows.size() > kMaxRows) m_rows.pop_back();
        show_passes();
        //The row that was at the top stays in sight
        m_filling = true;
        if (added > 0 && !m_rows.empty())
            m_passes->scrollToItem(m_passes->item((int)std::min<size_t>(added, m_rows.size() - 1), 0), QAbstractItemView::PositionAtTop);
        m_filling = false;
        return;
    }
    if (m_following) {
        m_rows = std::move(rows);
        m_first_abs = first;
    }
    show_passes();
}

void SectionTimerView::show_passes()
{
    m_filling = true;
    m_passes->setColumnHidden(9, !m_has_stack);
    m_passes->setRowCount((int)m_rows.size());
    for (size_t i = 0; i < m_rows.size(); i++) {
        const PassRow &p = m_rows[i];
        const int r = (int)i;
        put(m_passes, r, 0, QString::number(m_first_abs + i));
        put(m_passes, r, 1, p.section, p.entry >= 0 ? tr("entry %1").arg(hex4((unsigned int)p.entry)) : tr("opcode pair"));
        put(m_passes, r, 2, QString::number(p.frame));
        put(m_passes, r, 3, QString::number(p.t));
        put(m_passes, r, 4, hex4(p.pc));
        put(m_passes, r, 5, QString::number(p.gross));
        put(m_passes, r, 6, QString::number(p.net));
        put(m_passes, r, 7, QString::number(p.interrupts));
        put(m_passes, r, 8, hex4(p.sp));
        put(m_passes, r, 9, p.stack.section(' ', 0, 0), p.stack.isEmpty() ? QString() : tr("stack at the start marker: %1").arg(p.stack));
    }
    fit_columns(m_passes);
    if (m_following && !m_rows.empty()) m_passes->scrollToBottom();
    m_filling = false;
    if (!m_feature_on)
        m_passes_line->set_text(QString());
    else if (m_rows.empty())
        m_passes_line->set_text(m_ask.on ? tr("Passes: waiting for the emulator")
                                         : m_last_total ? tr("Passes: none kept in sight") : tr("Passes: none yet"));
    else
        m_passes_line->set_text(tr("Passes %1..%2 of %3%4")
                                    .arg(m_first_abs)
                                    .arg(m_first_abs + m_rows.size() - 1)
                                    .arg(m_last_total)
                                    .arg(m_following ? tr(", following the newest") : tr(", held (Newest follows again)")));
}

void SectionTimerView::show_error(const QString &text)
{
    m_error->setText(text);
    m_error->setVisible(!text.isEmpty());
}

void SectionTimerView::begin_add()
{
    m_edit_name.clear();
    m_kind->setEnabled(true);
    m_pair->clear();
    m_editor->show();
    show_error(QString());
    m_pair->setFocus();
}

bool SectionTimerView::begin_edit(int row)
{
    if (row < 0 || (size_t)row >= m_section_rows.size()) return false;
    const SectionRow &s = m_section_rows[(size_t)row];
    m_edit_name = s.name;
    m_kind->setCurrentIndex(s.opcode ? 1 : 0);
    m_kind->setEnabled(false);  // an update keeps the kind
    m_pair->setText(s.text);
    m_editor->show();
    show_error(QString());
    m_pair->setFocus();
    return true;
}

void SectionTimerView::cancel_edit()
{
    m_edit_name.clear();
    m_editor->hide();
    show_error(QString());
}

//A change as the REST body of POST section-timer (feature: PUT feature/sectiontimer): its answer later over the
//WebAPI, then a read
void SectionTimerView::act(const char * action)
{
    const std::string a = action;
    if (AddressRouter::read_only_at(this)) {
        show_error(tr("The emulator is not connected: the timer shows as it was last read"));
        if (!m_head.isEmpty()) show_head(m_head);  // the boxes as they were
        return;
    }
    QJsonObject request;
    if (a == "feature_on" || a == "feature_off") {
        request = QJsonObject{{"action", "feature"}, {"enabled", a == "feature_on"}};
    } else if (a == "opcodes_on" || a == "opcodes_off") {
        request = QJsonObject{{"action", "opcodes"}, {"enabled", a == "opcodes_on"}};
    } else if (a == "stop" || a == "clear") {
        request = QJsonObject{{"action", QString::fromStdString(a)}};
    } else if (a == "start") {
        //Again with the pairs listed now (both kinds), the stack choice and the ring's size
        QJsonArray sections, opcode_pairs;
        for (const SectionRow &s : m_section_rows) (s.opcode ? opcode_pairs : sections).append(s.text);
        request = QJsonObject{{"action", "start"}, {"sections", sections}, {"opcode_pairs", opcode_pairs},
                              {"stack", m_stack->isChecked()}};
        const QJsonObject markers = m_head.value("opcode_markers").toObject();
        if (!opcode_pairs.isEmpty()) request.insert("opcodes", true);
        else if (markers.value("allowed").toBool()) request.insert("opcodes", false);
        if (num(m_head, "capacity") > 0) request.insert("capacity", (qint64)num(m_head, "capacity"));
    } else if (a == "apply") {
        const QString text = m_pair->text().trimmed();
        if (text.isEmpty()) {
            show_error(tr("give the pair: name=ENTRY:EXIT[,EXIT] (address) or name=START:END (opcode)"));
            return;
        }
        if (m_edit_name.isEmpty())
            request = QJsonObject{{"action", "add"}, {"kind", m_kind->currentData().toString()}, {"pair", text}};
        else
            request = QJsonObject{{"action", "update"}, {"name", m_edit_name}, {"pair", text}};
    } else if (a == "remove") {
        const int row = m_sections->currentRow();
        if (row < 0 || (size_t)row >= m_section_rows.size()) {
            show_error(tr("select the pair to delete"));
            return;
        }
        request = QJsonObject{{"action", "remove"}, {"name", m_section_rows[(size_t)row].name}};
    } else {
        return;
    }
    send(request);
}

void SectionTimerView::send(const QJsonObject &request)
{
    const bool apply = request.value("action").toString() == "add" || request.value("action").toString() == "update";
    const bool start = request.value("action").toString() == "start";
    m_in_flight++;
    QPointer<SectionTimerView> self(this);
    e->section_timer_async(QJsonDocument(request).toJson(QJsonDocument::Compact).toStdString(),
                           [self, apply, start](const Emulator::GsJson &r) {
                               if (self == nullptr) return;
                               self->m_in_flight--;
                               if (!r.ok) {
                                   self->show_error(r.message.empty() ? tr("Refused") : QString::fromStdString(r.message));
                               } else {
                                   self->show_error(QString());
                                   if (apply) {
                                       self->m_edit_name.clear();
                                       self->m_editor->hide();
                                   }
                                   if (start) self->m_stack_touched = false;
                               }
                               self->refresh();
                           });
}

void SectionTimerView::pick(int row, bool pass)
{
    if (pass && row >= 0 && (size_t)row < m_rows.size()) {
        const PassRow &p = m_rows[(size_t)row];
        emit pass_picked(p.frame, p.tinframe, p.pc);
    } else if (!pass && row >= 0 && (size_t)row < m_section_rows.size()) {
        const SectionRow &s = m_section_rows[(size_t)row];
        if (!s.starts.empty()) emit address_picked(s.starts.front());
    }
}

void SectionTimerView::pass_menu(const QPoint &at)
{
    const int row = m_passes->rowAt(at.y());
    if (row < 0 || (size_t)row >= m_rows.size()) return;
    m_passes->selectRow(row);
    const PassRow p = m_rows[(size_t)row];
    QMenu menu(this);
    menu.addAction(tr("Go to this moment (TTD): frame %1, T %2").arg(p.frame).arg(p.t), this,
                   [this, p]() { emit pass_picked(p.frame, p.tinframe, p.pc); });
    menu.addAction(tr("Go to the start marker %1").arg(hex4(p.pc)), this, [this, p]() { emit address_picked(p.pc); });
    menu.exec(m_passes->viewport()->mapToGlobal(at));
}

void SectionTimerView::section_menu(const QPoint &at)
{
    const int row = m_sections->rowAt(at.y());
    if (row < 0 || (size_t)row >= m_section_rows.size()) return;
    m_sections->selectRow(row);
    const SectionRow s = m_section_rows[(size_t)row];
    QMenu menu(this);
    if (s.count) {
        const uint64_t frame = s.max_frame;
        const uint32_t tinframe = s.max_tinframe;
        const unsigned int pc = s.max_pc;
        menu.addAction(tr("Go to the longest pass (TTD): frame %1").arg(frame), this,
                       [this, frame, tinframe, pc]() { emit pass_picked(frame, tinframe, pc); });
        if (s.entry < 0)
            for (const unsigned int start : s.starts)
                menu.addAction(tr("Go to start %1").arg(hex4(start)), this, [this, start]() { emit address_picked(start); });
        menu.addSeparator();
    }
    if (s.entry >= 0) {
        const unsigned int entry = (unsigned int)s.entry;
        menu.addAction(tr("Go to entry %1").arg(hex4(entry)), this, [this, entry]() { emit address_picked(entry); });
        for (unsigned int x : s.exits) menu.addAction(tr("Go to exit %1").arg(hex4(x)), this, [this, x]() { emit address_picked(x); });
        menu.addSeparator();
    }
    menu.addAction(tr("Edit"), this, [this, row]() { begin_edit(row); });
    menu.addAction(tr("Delete"), this, [this]() { act("remove"); });
    menu.exec(m_sections->viewport()->mapToGlobal(at));
}
