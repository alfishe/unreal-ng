#pragma once

#include <QMap>
#include <QString>
#include <QWidget>

#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

class EmulatorContext;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QTableWidget;
class QToolButton;
class QWidget;

/// @file sectiontimerpane.h
/// @brief The debugger's "Section timer" side tab: marker profiling (breakpoints-and-traces.md §10, the core's
/// SectionTimerAnalyzer behind the feature `sectiontimer`). Top to bottom:
///   - the feature switch (Profiling), Start / Stop / Clear, the timer's state in one line;
///   - the opcode markers: their switch and the core's sentence (which pairs are on, or why not: Sprinter, Next);
///   - the sections table, one row per marker pair (address or opcode): its pair text, count, min, avg, max, net avg,
///     net max, interrupted, last, where the max started; Add / Edit / Delete with an inline editor row (kind, the pair
///     as the planes take it: "name=ENTRY:EXIT[,EXIT]" with labels or numbers, "name=START:END" opcodes), the core's
///     refusal shown under it; Stack words (taken at the next Start);
///   - the passes: the newest page of the ring (frame, T, gross, net, interrupts, SP, the stack words when recorded),
///     oldest at the top; scrolled to the top it loads the page before (one page per read), scrolled up it stops
///     following, Newest follows again.
/// A double click on a pass: the machine at the moment it started when TTD recorded it (passPicked: the owner seeks,
/// else shows the code at the pass's start marker); on a section: the code where its passes start (addressPicked).
/// The right click menus offer both, and the longest pass. The start addresses with each section's average go to the
/// disassembly as notes on those rows (codeNotesChanged).
///
/// Layout rules (owner, 2026-11-28): the side zone never widens. Long texts elide with the full text in the tooltip,
/// tables scroll inside, the buttons are tool buttons in short rows.
///
/// Reads (owner: no load on emulation): the pane never reads by itself; its owner calls refresh with a context it
/// holds a lease on, at stops and while the tab is in front of a running machine (the side tabs' 200 ms cadence), and
/// when the core says the timer changed (NC_SECTION_TIMER: refreshRequested). One refresh reads the statistics and at
/// most one page of passes (kPageRows); the reads take the analyzer's lock only, never the emulation thread. The
/// buttons emit actionRequested; the owner runs runAction under its lease (and its remote-control guard)
class SectionTimerPane : public QWidget
{
    Q_OBJECT

public:
    /// The passes one refresh reads at most, and the rows the passes table keeps at most (older pages loaded by
    /// scrolling up push the newest out beyond it)
    static constexpr size_t kPageRows = 256;
    static constexpr size_t kMaxRows = kPageRows * 8;

    explicit SectionTimerPane(QWidget* parent = nullptr);
    ~SectionTimerPane() override;

    /// Read the timer of `context` (under the caller's lease) and show it: the statistics, and the newest page of
    /// passes while following (or the page before the oldest row shown, after a scroll to the top). `live`: the
    /// machine runs
    void refresh(EmulatorContext* context, bool live);
    /// Another machine: nothing kept
    void reset();
    /// A button's verb on `context`: feature_on, feature_off, start, stop, clear, opcodes_on, opcodes_off, apply (the
    /// editor row: add, or update the pair being edited), remove (the selected section). False with `error` (also
    /// shown under the editor) when the core refused; nothing changed then
    bool runAction(EmulatorContext* context, const QString& action, QString* error = nullptr);

    /// The editor row for a new pair / for the pair of section row `row` (its kind stays)
    void beginAdd();
    bool beginEdit(int row);
    void cancelEdit();

    /// region <For the tests>
    QCheckBox* featureBox() const { return _feature; }
    QCheckBox* opcodesBox() const { return _opcodes; }
    QCheckBox* stackBox() const { return _stack; }
    QToolButton* button(const QString& action) const;
    QComboBox* kindBox() const { return _kind; }
    QLineEdit* pairEdit() const { return _pair; }
    QWidget* editor() const { return _editor; }
    QTableWidget* sections() const { return _sections; }
    QTableWidget* passes() const { return _passes; }
    /// The texts in full (the labels show them elided)
    QString statusText() const;
    QString opcodeText() const;
    QString errorText() const;
    QString passesCaption() const;
    /// The notes for the disassembly: a section's name and average on the rows its passes start at
    const QMap<uint16_t, QString>& codeNotes() const { return _codeNotes; }
    /// A line under the editor (a seek's outcome, a refusal); empty hides it
    void showNote(const QString& text) { showError(text); }
    bool following() const { return _following; }
    /// The absolute number of the first pass row (counted from the timer's first pass)
    uint64_t firstPass() const { return _firstAbs; }
    /// A scroll to the top: the next refresh reads the page before the oldest row
    void requestOlder();
    /// Follow the newest passes again
    void followNewest();
    /// Refreshes, and the passes the last one read
    int reads() const { return _reads; }
    size_t lastPageRead() const { return _lastPage; }
    /// The text of `table`'s row `row` under header `column`; empty when there is none
    static QString Cell(const QTableWidget* table, int row, const QString& column);
    /// endregion

signals:
    void actionRequested(const QString& action);
    /// Read again (the core said the timer changed, or the passes table wants an older page)
    void refreshRequested();
    /// Show the code at `address` (a section's entry or exit, the start marker of a pass)
    void addressPicked(uint16_t address);
    /// Go to the moment a pass started: TTD position (frame, tinframe in TTD time), its start marker at `pc`
    void passPicked(uint64_t frame, uint32_t tinframe, uint16_t pc);
    /// The disassembly notes changed (codeNotes)
    void codeNotesChanged();

private:
    struct PassRow
    {
        QString section;
        int entry = -1;  ///< the section's entry address (-1: an opcode pair, no address)
        uint64_t frame = 0;
        uint32_t t = 0;
        uint64_t gross = 0;
        uint64_t net = 0;
        uint32_t interrupts = 0;
        uint16_t sp = 0;
        uint16_t pc = 0;          ///< the start marker's address
        uint32_t tinframe = 0;    ///< t in TTD time (the seek's tinframe)
        bool hasStack = false;
        std::array<uint16_t, 8> stack{};
    };
    struct SectionRow
    {
        QString name;
        QString text;  ///< the pair as the planes take it ("nops=#8002:#800C", "op1=#40:#49")
        bool opcode = false;
        int entry = -1;
        std::vector<uint16_t> exits;
        std::vector<uint16_t> starts;  ///< where its passes started (an address pair: its entry)
        uint64_t count = 0;
        uint64_t avg = 0;
        uint64_t maxFrame = 0;         ///< the longest pass: frame, TTD time, start marker
        uint32_t maxTinframe = 0;
        uint16_t maxPc = 0;
    };

    QToolButton* addButton(class QBoxLayout* row, const QString& action, const QString& text, const QString& tooltip);
    QTableWidget* makeTable(const QStringList& columns);
    void showPasses();
    void showError(const QString& text);
    void onPassesScrolled(int value);
    void pickRow(int row, bool pass);
    void showSectionMenu(const QPoint& at);
    void showPassMenu(const QPoint& at);
    void updateCodeNotes();

    QCheckBox* _feature = nullptr;
    QCheckBox* _opcodes = nullptr;
    QCheckBox* _stack = nullptr;
    class SectionTimerElidedLabel* _status = nullptr;
    class SectionTimerElidedLabel* _opcodeLine = nullptr;
    class SectionTimerElidedLabel* _passesLine = nullptr;
    QLabel* _error = nullptr;
    QWidget* _editor = nullptr;
    QComboBox* _kind = nullptr;
    QLineEdit* _pair = nullptr;
    QTableWidget* _sections = nullptr;
    QTableWidget* _passes = nullptr;
    QToolButton* _newest = nullptr;
    std::vector<std::pair<QString, QToolButton*>> _buttons;

    std::string _emulatorId;          ///< the machine shown: another one starts afresh
    uint64_t _observer = 0;           ///< the NC_SECTION_TIMER observer
    std::vector<SectionRow> _sectionRows;
    QMap<uint16_t, QString> _codeNotes;
    QString _editName;                ///< the pair being edited (empty: a new one)
    bool _stackTouched = false;       ///< the user set Stack words since the last read (else it follows the timer)
    bool _featureOn = false;
    bool _hasStack = false;           ///< the timer records the stack words
    size_t _capacity = 0;

    std::deque<PassRow> _rows;
    uint64_t _firstAbs = 0;           ///< the number of _rows.front()
    uint64_t _lastTotal = 0;
    bool _following = true;
    bool _wantOlder = false;
    bool _filling = false;            ///< the table is being filled: its scroll is not the user's
    int _reads = 0;
    size_t _lastPage = 0;
};
