// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: The debugger window, header

#pragma once

#include <vector>

#include "dialogs/genericdbgwnd.h"
#include "emulator/emulator.h"
#include "nextviews.h"

class QAction;
class QLabel;
class QLineEdit;
class QSplitter;
class QToolBar;
class QToolButton;
class QTabWidget;
class QTimer;
class BankStrip;
class DisasmView;
class RegistersView;
class FlagsView;
class MemoryTabs;
class MemoryView;
class StackView;
class BreakpointsView;
class HistoryView;
class DevicesView;
class DeviceTabs;
class AddressRouter;
class TtdControls;
class GsMonitorView;
class GsSendView;
class GsCardTab;
class GsDispatchView;
class GsUnknownView;
class GsObjectsView;
class GsWritersView;
class GsProfilerView;
class SectionTimerView;
class GsEventsView;
class GsCoverageView;
class GsHeatmapView;
class TwinTimeline;

//One window for the whole machine. Each processor has a tab with its listing,
//registers and flags; below are the memory dumps (each processor's address
//space, the mappers, the memories, any other device on demand) and the stack,
//the breakpoints, the history and the devices of the processor in front.
//The window pauses and steps the machine through the emulator's debugger
//calls (Emulator::debug_pause() and the rest): a step is a step in time, and
//a breakpoint of any processor pauses all of them
class DebuggerWindow : public GenericDbgWnd
{
    Q_OBJECT
public:
    DebuggerWindow(QWidget *parent, Emulator * e);
    ~DebuggerWindow() override;

    void select_cpu(CPU * cpu);
    //The scale of the whole window (not in ecat): its fonts, and the
    //rows, columns and icons measured in them; the window keeps its size
    void set_zoom(double zoom);
    double zoom() const;
    //The processor whose tab is in front
    CPU * current_cpu();
    //The last stop the window has taken (not in ecat): its number (Emulator::debug_stop_serial). A stop brings its
    //processor's tab to the front once, when the window takes it; the events after it leave the tab alone
    uint64_t taken_stop() const { return m_stop_serial; }

    //The GUI control plane's way in (guiplane/, not in ecat): the listing and the dump of the processor in front;
    //shown: the dump's tab in front
    DisasmView * current_code();
    //The machine's own processor (the first tab), whose history the time travel records
    CPU * main_cpu() { return m_panes.empty() ? nullptr : m_panes.front().cpu; }
    //Every processor with a tab, the machine's own first (not in ecat: the GUI control plane's debugger.select_cpu)
    std::vector<CPU *> cpus() const
    {
        std::vector<CPU *> r;
        for (const CpuPane &p : m_panes) r.push_back(p.cpu);
        return r;
    }
    MemoryView * current_memory(bool shown = false);
    //The pane the keyboard is in: "disassembly", "registers", "memory", "stack", or "" (none of them)
    QString focused_pane();
    bool focus_pane(const QString &name);
    void move_pane_focus(int delta);
    //A key into the pane the keyboard is in (the listing when it is in none)
    void send_pane_key(int key);
    //Where the dump of the processor in front goes when the machine stops: a register ("pc", "sp", "bc", "de",
    //"hl", "ix", "iy") or "off"
    bool set_memory_follow(const QString &name);
    QString memory_follow() const { return m_memory_follow.isEmpty() ? QString("off") : m_memory_follow; }
    //The machine is held (paused, a step made): the steps and the run to the cursor can be made
    bool held();
    //F4 and F2 at the cursor of the listing in front; false when the machine is not held, or only seen
    bool run_to_cursor();
    bool toggle_breakpoint_at_cursor();
    //Not in ecat (gs-debugger P5.4): a sound card's CPU run to a moment, the Run to menu's card entries: `until`
    //"cycle" / "main_t" (value: the card cycle / the main CPU's T of the frame), "int", "command". The card in front,
    //else the first one; the core's message joins the state label when the run has ended (a remote machine's later:
    //answer is filled only when it ended before the return). False when not held or without a card
    bool card_run_to(const QString &until, uint64_t value, Emulator::CardRunAnswer * answer = nullptr);
    //The card CPU the card actions act on: the one in front, else the first card's; nullptr without a card
    CPU * card_cpu();
    //Step other (Alt+F11): one instruction of the CPU not in front (main from a card's tab, the card from main's);
    //the tab in front stays
    bool step_other();
    //The state label's text
    QString state_text() const;
    //The ZX-DMA banner shown over the main CPU's listing and dump (gui-card-debugger S4), empty when none
    QString zxdma_banner_text() const;
    //The time travel group of the toolbar (not in ecat): the self-check drives it
    TtdControls * ttd() { return m_ttd; }
    //The GS monitor tab (gs-debugger P5.6), among the card tabs
    GsMonitorView * gs_monitor() const { return m_gs_monitor; }
    //The GS send tab (gs-debugger P5.6), right after GS monitor
    GsSendView * gs_send() const { return m_gs_send; }
    //The GS send tab to the front with the picker focused (the monitor's Send..., Ctrl+Shift+S); false while hidden
    bool show_gs_send();
    //The GS analysis tabs (gui-card-debugger A5.2a), after the card tabs
    GsDispatchView * gs_dispatch() const { return m_gs_dispatch; }
    GsUnknownView * gs_unknown() const { return m_gs_unknown; }
    GsObjectsView * gs_objects() const { return m_gs_objects; }
    GsWritersView * gs_writers() const { return m_gs_writers; }
    GsProfilerView * gs_profiler() const { return m_gs_profiler; }
    SectionTimerView * section_timer() const { return m_section_timer; }
    GsEventsView * gs_events() const { return m_gs_events; }
    GsCoverageView * gs_coverage() const { return m_gs_coverage; }
    GsHeatmapView * gs_heatmap() const { return m_gs_heatmap; }
    //The twin timeline (gui-card-debugger A5.1): the strip under the toolbar, shown with a card CPU
    TwinTimeline * timeline() const { return m_timeline; }
    //Its switch (the toolbar's "GS timeline", off by default, kept as Debugger/show_gs_timeline)
    QAction * timeline_action() const { return m_timeline_action; }

signals:
    //The views were read again: after a stop, and while the machine runs
    void views_refreshed();

public slots:
    void update_view() override;

private slots:
    void on_debug_event();
    void follow_data();
    void on_timer();

protected:
    void closeEvent(QCloseEvent *event) override;
    //Ctrl + the wheel anywhere in the window: the scale
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct CpuPane {
        CPU * cpu;
        QLabel * banner;    //The ZX-DMA banner over the main CPU's listing (S4), null on a card's
        BankStrip * banks;
        DisasmView * code;
        RegistersView * regs;
        FlagsView * flags;
        QSplitter * split;
    };

    Emulator * e;
    std::vector<CpuPane> m_panes;
    QTabWidget * m_cpu_tabs;
    MemoryTabs * m_memory_tabs;
    QTabWidget * m_side_tabs;
    QSplitter * m_split_main;
    QSplitter * m_split_bottom;
    StackView * m_stack;
    BreakpointsView * m_breakpoints;
    HistoryView * m_history;
    DevicesView * m_devices;
    //The Devices side tab: the reports' tree (m_devices, "All") and a tab per device board
    DeviceTabs * m_device_tabs;
    SectionTimerView * m_section_timer;
    std::vector<NextTab> m_next_tabs;
    //a General Sound card's (or the MultiSound's GS), a NeoGS's and the LW player's own too (gs-debugger P5.1, P5.5)
    std::vector<NextTab> m_card_tabs;
    //The GS monitor (gui-card-debugger A5.3): after GS protocol, shown with the card tabs, following their card
    GsMonitorView * m_gs_monitor = nullptr;
    //The send console (A5.3): right after GS monitor, shown with it
    GsSendView * m_gs_send = nullptr;
    //The analysis tabs (A5.2a Dispatch, Unknown, Objects, Writers): after the card tabs (eCat has no View menu to
    //open them from), shown with the card tabs, following their card
    GsDispatchView * m_gs_dispatch = nullptr;
    GsUnknownView * m_gs_unknown = nullptr;
    GsObjectsView * m_gs_objects = nullptr;
    GsWritersView * m_gs_writers = nullptr;
    GsProfilerView * m_gs_profiler = nullptr;
    GsEventsView * m_gs_events = nullptr;
    GsCoverageView * m_gs_coverage = nullptr;
    GsHeatmapView * m_gs_heatmap = nullptr;
    std::vector<GsCardTab *> m_gs_analysis;
    //The twin timeline (A5.1): full width between the toolbar and the panes, only with a card CPU
    TwinTimeline * m_timeline = nullptr;
    QAction * m_timeline_action = nullptr;
    //The strip shown: a card CPU and the switch on (off: hidden, nothing read or armed)
    void update_timeline_shown();
    void update_next_tabs();
    NextReportView * next_view_in_sight() const;
    QLabel * m_state;
    QToolBar * m_toolbar;
    QLabel * m_zoom_label;
    QFont m_ui_font;        //The window's font at 100 %
    int m_wheel_zoom;       //Wheel turns not yet a step of the scale
    double m_zoom;          //The scale the window has
    QLineEdit * m_goto;
    QTimer * m_timer;
    QAction * m_run;
    QAction * m_pause;
    QAction * m_run_free;
    QAction * m_to_pc;
    QAction * m_step_action;
    QAction * m_step_over;
    QAction * m_step_out;
    QAction * m_to_cursor;
    QAction * m_go;
    QAction * m_bp_add;
    QAction * m_bp_remove;
    QAction * m_bp_toggle;
    QAction * m_bp_clear;
    QToolButton * m_bp_events;
    QToolButton * m_run_to_menu;     //Run to: the card's moments (gs-debugger P5.4), with a card
    QAction * m_run_to_menu_action;  //its place in the toolbar
    QAction * m_step_other;          //Alt+F11
    QAction * m_select_main;         //Ctrl+1
    QAction * m_select_card;         //Ctrl+2
    QString m_run_message;           //The last card run's message, until the next command
    bool m_keep_front = false;       //The stop of a Step other leaves the tab in front
    TtdControls * m_ttd = nullptr;
    unsigned int m_serial;
    uint64_t m_data_serial = 0;   //the remote machine's answers the views have read (follow_data)
    bool m_data_pending = false;
    bool m_paused;
    uint64_t m_stop_serial = 0;
    bool m_online = true;
    bool follow_online();
    AddressRouter * m_router;
    //The machine only seen or changed too: every view follows (editors closed, actions off)
    void set_read_only(bool on);
    int m_device_tick;
    QString m_memory_follow;    //The register the dump follows, "" none
    //The dump of the processor in front at the register it follows
    void follow_register();

    CpuPane * pane();
    QString code_text(unsigned int address);
    //In the listing of that processor
    QString code_text(CPU * cpu, unsigned int address);
    void build_toolbar(QWidget * host);
    //Every view read again; a stop also brings PC into view
    void refresh_all(bool stopped);
    void refresh_side();
    //What the next stop shows changes against
    void mark_all();
    void show_state();
    //The followed card's line at the last stop (gs-debugger A6 S1): the `gs` report's strip (the MultiSound's: its
    //gs part's), empty without a card
    QString m_card_strip;
    QString read_card_strip() const;
    //The NeoGS ZX-DMA banner (S4) over the main CPU's listing and dump, its run-time bytes marked in the listing:
    //read at the stops and, while the machine runs, with the card line
    QString m_zxdma_banner;
    void refresh_banner();
    //While the machine runs: the card line and the banner, every Emulator::live_card_ms
    qint64 m_card_live_ms = -1;
    void follow_card_live();
    //The card the card tabs follow: "gs", "ms", "" none; "?" before the first look
    std::string m_card_source = "?";
    void update_cursor();
    //What can be done now: the steps only while the machine is held, the
    //run while it is not running already
    void update_actions();
    void run_command(void (*command)(Emulator *, CPU *));
    void save_layout();
    void zoom_step(int steps);
    void restore_layout();
};

GenericDbgWnd * CreateDebuggerWindow(QWidget *parent, Emulator * e, ComputerDevice * d);
