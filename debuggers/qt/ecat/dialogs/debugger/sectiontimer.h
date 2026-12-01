// unreal-debugger (not in ecat): the section timer's tab (marker profiling; breakpoints-and-traces §10, the feature
// `sectiontimer`), one of the side tabs after Devices:
//   Profiling  the feature on / off (on starts the timer with the default markers, off frees all of it); Start (again
//              with the pairs listed and Stack words), Stop, Clear; the state in one line
//   Opcode markers  on / off where the machine allows them, the core's explanation where it does not (a Sprinter's
//              or a Next's LD r,r are their own); Stack words (taken at the next Start)
//   Pairs      Add / Edit / Delete, an inline editor (kind, name=ENTRY:EXIT or name=START:END), the core's refusal
//              under it
//   Sections   a row a pair: count, min, avg, max, net avg / max, interrupted, last, where the longest started
//   Passes     the ring's newest page (256 rows), the page before at the top of the scroll (one page a read); a
//              double click seeks the time-travel recording to the moment the pass started (pass_picked), else the
//              code at its start marker; the start addresses with each section's average are notes for the listing
// Every read is the timer's result as JSON (Emulator::read_section_timer: in process on this thread under the
// analyzer's lock only, over the WebAPI a cached GET; never a pause, never a session); every change goes through
// Emulator::section_timer_async (over the WebAPI a command on its own lane, its answer later). While in sight: at the
// window's stops, and every max(200, live_card_ms) ms while the machine runs or, paused, when the core says the
// timer changed (in process) or always (over the WebAPI, which has no event for it here)

#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include <QJsonObject>
#include <QMap>
#include <QWidget>

#include "emulator/emulator.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTimer;
class SectionTimerLine;

class SectionTimerView : public QWidget
{
    Q_OBJECT
public:
    static const unsigned int kPageRows = 256;   // passes a read
    static const unsigned int kMaxRows = 2048;   // passes held in the table

    explicit SectionTimerView(Emulator * e, QWidget *parent);
    //Reads the timer once (the head, at most one page of passes) and shows it
    void refresh();

    //For the self-check
    QCheckBox * feature_box() const { return m_feature; }
    QCheckBox * opcodes_box() const { return m_opcodes; }
    QCheckBox * stack_box() const { return m_stack; }
    QPushButton * button(const char * action) const;
    QComboBox * kind_box() const { return m_kind; }
    QLineEdit * pair_edit() const { return m_pair; }
    QWidget * editor() const { return m_editor; }
    QTableWidget * sections() const { return m_sections; }
    QTableWidget * passes() const { return m_passes; }
    QString status_text() const;
    QString opcode_text() const;
    QString error_text() const;
    QString passes_caption() const;
    bool following() const { return m_following; }
    uint64_t first_pass() const { return m_first_abs; }
    unsigned int reads() const { return m_reads; }
    unsigned int last_page_read() const { return m_last_page; }
    //Changes waiting for their answer (over the WebAPI)
    int in_flight() const { return m_in_flight; }
    void begin_add();
    bool begin_edit(int row);
    void cancel_edit();
    void request_older();
    void follow_newest();
    //The cell of `column` (its title) in `row`
    static QString cell(const QTableWidget * table, int row, const QString &column);

    //The notes for the listing: a section's name and average on the rows its passes start at
    const QMap<unsigned int, QString> &code_notes() const { return m_code_notes; }
    //A line under the editor (a seek's outcome, a refusal); empty hides it
    void show_note(const QString &text) { show_error(text); }

signals:
    //The moment a pass started: TTD position (frame, tinframe in TTD time), its start marker at `pc`
    void pass_picked(uint64_t frame, uint32_t tinframe, unsigned int pc);
    void code_notes_changed();
    //A section's entry or exit: the window shows the main CPU's code there
    void address_picked(unsigned int address);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    struct SectionRow {
        QString name;
        QString text;
        bool opcode = false;
        int entry = -1;
        std::vector<unsigned int> exits;
        std::vector<unsigned int> starts;  // where its passes started (an address pair: its entry)
        uint64_t count = 0;
        uint64_t avg = 0;
        uint64_t max_frame = 0;            // the longest pass: frame, TTD time, start marker
        uint32_t max_tinframe = 0;
        unsigned int max_pc = 0;
    };
    struct PassRow {
        QString section;
        int entry = -1;
        uint64_t frame = 0;
        uint32_t t = 0;
        uint64_t gross = 0;
        uint64_t net = 0;
        uint32_t interrupts = 0;
        uint16_t sp = 0;
        unsigned int pc = 0;      // the start marker's address
        uint32_t tinframe = 0;    // t in TTD time (the seek's tinframe)
        QString stack;
    };
    //A page asked for and not answered yet (over the WebAPI): asked again, the same, until it comes
    struct PageAsk {
        bool on = false;
        bool older = false;
        uint64_t offset = 0;
        unsigned int limit = 0;
        uint64_t before = 0;  // older: the first row shown when it was asked
    };

    QPushButton * add_button(class QBoxLayout * row, const char * action, const QString &text, const QString &tip);
    QTableWidget * make_table(const char * name, const QStringList &columns);
    void on_timer();
    void act(const char * action);
    void send(const QJsonObject &request);
    void show_error(const QString &text);
    void show_head(const QJsonObject &head);
    void take_page(const QJsonObject &page, const PageAsk &ask);
    void show_passes();
    void on_scrolled(int value);
    void pick(int row, bool pass);
    void section_menu(const QPoint &at);
    void pass_menu(const QPoint &at);
    void update_code_notes();

    Emulator * e;
    QCheckBox * m_feature;
    QCheckBox * m_opcodes;
    QCheckBox * m_stack;
    SectionTimerLine * m_status;
    SectionTimerLine * m_opcode_line;
    QWidget * m_editor;
    QComboBox * m_kind;
    QLineEdit * m_pair;
    QLabel * m_error;
    QTableWidget * m_sections;
    SectionTimerLine * m_passes_line;
    QPushButton * m_newest;
    QTableWidget * m_passes;
    QTimer * m_timer;
    std::vector<std::pair<std::string, QPushButton *>> m_buttons;

    QJsonObject m_head;
    std::vector<SectionRow> m_section_rows;
    QMap<unsigned int, QString> m_code_notes;
    std::deque<PassRow> m_rows;
    uint64_t m_first_abs = 0;
    uint64_t m_last_total = 0;
    bool m_feature_on = false;
    bool m_has_stack = false;
    bool m_following = true;
    bool m_want_older = false;
    bool m_filling = false;
    bool m_stack_touched = false;
    PageAsk m_ask;
    QString m_edit_name;
    uint64_t m_seen_serial = ~0ull;
    unsigned int m_reads = 0;
    unsigned int m_last_page = 0;
    int m_in_flight = 0;
};
