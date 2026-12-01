#include "debuggerwindow.h"
#include "debugger/debuggercardrun.h"
#include "debugger/debuggercpu.h"
#include "debugger/devicetabs.h"
#include "debugger/sectiontimerpane.h"
#include "debugger/debuggertimetravel.h"
#include "debugger/ttd/ttdcontrol.h"
#include "debugger/ttd/ttdsession.h"
#include "emulator/remotecontrolguard.h"

#include <QShortcut>
#include <QBoxLayout>
#include <QColor>
#include <QCoreApplication>
#include <QDialog>
#include <QGroupBox>
#include <QHeaderView>
#include <QInputDialog>
#include <QMessageBox>
#include <QLineEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <Qt>

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <set>

#include "QHexView/model/buffer/qmemorybuffer.h"
#include "debugger/breakpointdialog.h"
#include "debugger/breakpointeditor.h"
#include "debugger/breakpointstopline.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/metadatasettings.h"
#include "debugger/devicememorydialog.h"
#include "debugger/disksectordialog.h"
#include "debugger/diskfilesdialog.h"
#include "debugger/livesourcewindow.h"
#include "debugger/boardpane.h"
#include "debugger/cardpanes.h"
#include "debugger/gslwpane.h"
#include "debugger/gsanalysispane.h"
#include "debugger/gscpuanalysispane.h"
#include "debugger/gsmonitorpane.h"
#include "debugger/gssendpane.h"
#include "debugger/twintimelineview.h"
#include "debugger/nextpanes.h"
#include "emulator/emulatorcontext.h"
#include "debugger/reportpane.h"
#include "debugger/markup/memorymarkup.h"
#include "debugger/panefocus.h"
#include "debugger/pchistorypane.h"
#include "debugger/porteventsdialog.h"
#include "debugger/portwatchdialog.h"
#include "debugger/rtcdialog.h"
#include "debugger/zxdmatraceview.h"
#include "debugger/ports/portwrite.h"
#include "debugger/labeleditor.h"
#include "debugvisualizationwindow.h"
#include "emulator/emulator.h"
#include "emulator/execution/runcontrol.h"
#include "emulator/readoutschanged.h"
#include "debugger/targets/cpuview.h"
#include "widgets/speedcontrolwidget.h"
#include "widgets/tabscrollarrows.h"
#include "ui_debuggerwindow.h"

/// region <Constructor / destructors>

DebuggerWindow* DebuggerWindow::Of(QWidget* widget)
{
    for (QWidget* at = widget; at; at = at->parentWidget())
        if (auto* window = qobject_cast<DebuggerWindow*>(at))
            return window;
    return nullptr;
}

DebuggerWindow::DebuggerWindow(std::shared_ptr<Emulator> emulator, QWidget* parent) : QWidget(parent), ui(new Ui::DebuggerWindow)
{
    _emulator = emulator;
    _curPageOffset = 0;  // Initialize to 0 to prevent uninitialized memory access

    // Instantiate all child widgets (UI form auto-generated)
    ui->setupUi(this);

    // Panels: one frame style for all of them (the speed control's), the panels' text in the window's monospace font
    // (a group box's style sheet font would pass its small title size down to the contents)
    // The splitter's third pane, right of the disassembly: tabs of every view the machine has, the PC history (recording
    // while its tab is in front) and, on a ZX Spectrum Next, its panes (NextREG, MMU, Copper, Sprites, DMA, CTC / IM2)
    _sideGroup = new QGroupBox("PC history", this);
    _sideGroup->setObjectName("historyGroup");
    QVBoxLayout* historyLayout = new QVBoxLayout(_sideGroup);
    historyLayout->setSpacing(0);
    _sideTabs = new QTabWidget(_sideGroup);
    _sideTabs->setObjectName("debuggerSideTabs");
    _sideTabs->setDocumentMode(true);
    // The macOS style turns scroll buttons off: the bar's minimum width is then every tab together, and each card
    // tab widened the window. Names stay whole; the bar scrolls when they do not fit, an arrow at each end; the wheel
    // over the bar switches tabs
    UseEndScrollArrows(_sideTabs->tabBar());
    UseWheelToSwitchTabs(_sideTabs->tabBar());
    _pcHistoryPane = new PcHistoryPane(_emulator, _sideTabs);
    _sideTabs->addTab(_pcHistoryPane, "PC history");
    for (const NextPanes::Pane& pane : NextPanes::Create(_sideTabs))
    {
        const int index = _sideTabs->addTab(pane.pane, pane.title);
        _sideTabs->setTabToolTip(index, pane.tooltip);
        _sideTabs->setTabVisible(index, false);
        _nextPanes.push_back(pane.pane);
    }
    for (const CardPanes::Pane& pane : CardPanes::Create(_sideTabs, _cardFollow))
    {
        const int index = _sideTabs->addTab(pane.widget(), pane.title);
        _sideTabs->setTabToolTip(index, pane.tooltip);
        _sideTabs->setTabVisible(index, false);
        if (BoardPane* board = pane.board)
            connect(board, &BoardPane::actionRequested, this,
                    [this, board](const QString& id, const QString& action, const QString& arg) { runBoardAction(board, id, action, arg); });
        if (BoardPane* board = pane.board)
            connect(board, &BoardPane::uiActionRequested, this, [this](const QString&, const QString& id) {
                if (id == QLatin1String(CardPanes::kOpenMediaPanel))
                    emit mediaPanelRequested(QString::fromLatin1(CardPanes::kSdSlot));
            });
        if (ZxDmaTraceView* trace = pane.trace)
            connectZxDmaTrace(trace);
        if (GsMonitorPane* monitor = pane.monitor)
            connectGsMonitor(monitor);
        if (GsSendPane* sendPane = pane.send)
            connectGsSend(sendPane);
        if (GsAnalysisPane* analysisPane = pane.analysis)
            connectGsAnalysis(analysisPane);
        if (GsCpuAnalysisPane* cpuPane = pane.cpuAnalysis)
            connectGsCpuAnalysis(cpuPane);
        _cardPanes.push_back(pane);
    }
    // The Devices tab, after the card's: every device board of the machine, one inner tab each (the planes'
    // /debug/boards; hand-written GS / NeoGS boards, then a board per device report), drawn by the board renderer
    _deviceTabs = new DeviceTabs(_sideTabs);
    {
        const int index = _sideTabs->addTab(_deviceTabs, "Devices");
        _sideTabs->setTabToolTip(index, "Every device board of the machine, one tab each: the screen, contention, sound "
                                        "chips, disk controller, RTC, a Next's or Sprinter's registers, a sound card's "
                                        "boards (board / /debug/boards on every plane)");
        _sideTabs->setTabVisible(index, false);
    }
    connect(_deviceTabs, &DeviceTabs::currentChanged, this, [this]() {
        if (_sideTabs->currentWidget() == _deviceTabs)
            refreshNextPanes(_emulator && !_emulator->IsPaused());
    });
    connect(_deviceTabs, &DeviceTabs::actionRequested, this,
            [this](BoardPane* pane, const QString& board, const QString& action, const QString& arg) {
                runBoardAction(pane, board, action, arg);
            });
    // The Section timer tab, after Devices: marker profiling (the feature sectiontimer), every machine
    _sectionTimer = new SectionTimerPane(_sideTabs);
    {
        const int index = _sideTabs->addTab(_sectionTimer, "Section timer");
        _sideTabs->setTabToolTip(index, "Marker profiling: the T-states of code between markers (opcode markers in your "
                                        "own code, address pairs on any code), every pass and its statistics, net of "
                                        "interrupts (the feature sectiontimer; section-timer on every plane)");
    }
    connectSectionTimer();
    historyLayout->addWidget(_sideTabs);
    // Ctrl+Shift+S (gui-card-debugger.md A5.3): the GS send tab in front when a card shows it
    auto* sendShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+S")), this);
    connect(sendShortcut, &QShortcut::activated, this, &DebuggerWindow::showGsSend);
    ui->mainSplitter->addWidget(_sideGroup);
    connect(_sideTabs, &QTabWidget::currentChanged, this, [this]() {
        if (_sideTabs->currentWidget() == _deviceTabs)
            listDeviceBoards(false);  // brought to the front: the boards as they are now (a chip switched on since)
        updateSidePane();
        refreshNextPanes(_emulator && !_emulator->IsPaused());
    });
    _nextPanesTimer = new QTimer(this);
    _nextPanesTimer->setInterval(200);
    connect(_nextPanesTimer, &QTimer::timeout, this, [this]() {
        if (_emulator && !_emulator->IsPaused())
            refreshNextPanes(true);
    });

    const QFont panelFont = font();
    for (QWidget* contents : std::initializer_list<QWidget*>{ui->registersWidget, ui->stackWidget,
                                                              ui->memorypagesWidget, ui->hexView,
                                                              ui->disassemblerWidget, _sideTabs})
        contents->setFont(panelFont);
    setStyleSheet(QStringLiteral(R"(
        QGroupBox#registersGroup, QGroupBox#stackGroup, QGroupBox#pagesGroup, QGroupBox#memoryGroup,
        QGroupBox#disasmGroup, QGroupBox#historyGroup {
            font-family: "Consolas", "Monaco", "Courier New", monospace;
            font-size: 11px;
            border: 1px solid palette(mid);
            border-radius: 4px;
            margin-top: 8px;
            padding: 8px 6px 4px 6px;
        }
        QGroupBox#registersGroup::title, QGroupBox#stackGroup::title, QGroupBox#pagesGroup::title,
        QGroupBox#memoryGroup::title, QGroupBox#disasmGroup::title, QGroupBox#historyGroup::title {
            subcontrol-origin: margin;
            subcontrol-position: top left;
            left: 8px;
            padding: 0 4px;
            color: palette(text);
        }
        QTabBar#debuggerCpuTabs::tab {
            padding: 3px 14px;
            margin-right: 2px;
            border: 1px solid transparent;
            border-bottom: 2px solid transparent;
            border-top-left-radius: 4px;
            border-top-right-radius: 4px;
            background: transparent;
            color: palette(text);
        }
        QTabBar#debuggerCpuTabs::tab:hover:!selected {
            background: palette(midlight);
        }
        QTabBar#debuggerCpuTabs::tab:selected {
            border: 1px solid palette(mid);
            border-bottom: 2px solid palette(highlight);
            background: palette(base);
        }
    )"));
    ui->mainSplitter->setStretchFactor(0, 0);
    ui->mainSplitter->setStretchFactor(1, 1);
    ui->mainSplitter->setStretchFactor(2, 0);
    ui->mainSplitter->setSizes({400, 640, 380});

    // Create floating toolbar
    // toolBar = new QToolBar("Debugger toolbar", this);
    // toolBar->setMovable(true);
    // toolBar->setFloatable(true);
    // toolBar->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
    // toolBar->setWindowFlags(Qt::Tool);
    toolBar = new QToolBar("Debugger toolbar");

    // Set toolbar stylesheet for consistent disabled state appearance on Linux
    // Linux themes often don't properly gray out disabled buttons
#ifdef Q_OS_LINUX
    toolBar->setStyleSheet(R"(
        QToolBar {
            spacing: 2px;
            padding: 2px;
        }
        QToolButton {
            border: 1px solid #888888;
            border-radius: 3px;
            padding: 4px 8px;
            margin: 1px;
            background-color: #f0f0f0;
        }
        QToolButton:hover {
            background-color: #e0e0e0;
            border-color: #666666;
        }
        QToolButton:pressed {
            background-color: #d0d0d0;
        }
        QToolButton:disabled {
            color: #999999;
            background-color: #e8e8e8;
            border-color: #cccccc;
        }
    )");
#endif

    // Set toolbar size
    QSize toolbarSize = QSize(360, 32);
    toolBar->resize(toolbarSize);

    QWidget* spacer = new QWidget();
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    // Populate actions
    continueAction = toolBar->addAction("Continue");
    pauseAction = toolBar->addAction("Pause");
    stepInAction = new QAction("Step In", this);
    stepInAction->setIcon(QIcon::fromTheme("debug-step-into"));
    connect(stepInAction, &QAction::triggered, this, &DebuggerWindow::stepIn);
    toolBar->addAction(stepInAction);

    stepOverAction = new QAction("Step Over", this);
    stepOverAction->setIcon(QIcon::fromTheme("debug-step-over"));
    connect(stepOverAction, &QAction::triggered, this, &DebuggerWindow::stepOver);
    toolBar->addAction(stepOverAction);

    stepOutAction = new QAction("Step Out", this);
    stepOutAction->setIcon(QIcon::fromTheme("debug-step-out"));
    connect(stepOutAction, &QAction::triggered, this, &DebuggerWindow::stepOut);
    toolBar->addAction(stepOutAction);

    frameStepAction = new QAction("Frame step", this);
    connect(frameStepAction, &QAction::triggered, this, &DebuggerWindow::frameStep);
    toolBar->addAction(frameStepAction);

    waitInterruptAction = toolBar->addAction("Wait INT");

    // Atomic stepping dropdown button
    atomicStepMenu = new QMenu("Advanced Step", this);
    runTStatesAction = atomicStepMenu->addAction("Run T-States...");
    runToScanlineAction = atomicStepMenu->addAction("Run to Scanline...");
    runNScanlinesAction = atomicStepMenu->addAction("Run N Scanlines...");
    runToPixelAction = atomicStepMenu->addAction("Run to Screen Pixel");
    runToInterruptAction = atomicStepMenu->addAction("Run to Interrupt");

    atomicStepButton = new QToolButton(this);
    atomicStepButton->setText("Adv Step \u25BE");
    atomicStepButton->setMenu(atomicStepMenu);
    atomicStepButton->setPopupMode(QToolButton::InstantPopup);
    toolBar->addWidget(atomicStepButton);

    // Time travel (TTD branches debuggers.md §4): shown only while a recorded history exists
    _timeTravel = new DebuggerTimeTravel(this, toolBar, nullptr);
    connect(_timeTravel, &DebuggerTimeTravel::moved, this, [this]() {
        clearStopBanner();   // the machine moved in time
        updateState();
        emit screenRefreshRequested();
    });
    connect(_timeTravel, &DebuggerTimeTravel::showInTtdPanel, this, &DebuggerWindow::showInTtdPanelRequested);
    _timeTravel->setCpu([this]() { return currentCpu(); });

    // Create toolbar actions
    resetAction = new QAction("Reset", this);
    toolBar->addAction(resetAction);
    portOutAction = new QAction("Port OUT...", this);
    portOutAction->setToolTip("Write a port like a CPU OUT (paging, TS-Conf registers); no breakpoints, a TTD tool edit");
    toolBar->addAction(portOutAction);
    deviceMemoryAction = new QAction("Device memory", this);
    deviceMemoryAction->setToolTip("Memory a device owns outside RAM / ROM (Sprinter vram, TS-Conf cram / sfile): view and edit");
    toolBar->addAction(deviceMemoryAction);
    diskSectorAction = new QAction("Disk sector", this);
    diskSectorAction->setToolTip("View and edit a floppy sector's data field (CRC recalculated, the image counts as modified)");
    toolBar->addAction(diskSectorAction);
    diskFilesAction = new QAction("Disk files", this);
    diskFilesAction->setToolTip("The files on a disk with their source formats: open an assembler source as text, export it, convert it");
    toolBar->addAction(diskFilesAction);
    liveSourceAction = new QAction("Live source", this);
    liveSourceAction->setToolTip("The source an assembler (ALASM, TASM 4.12) holds in RAM, followed while you type: its labels in the debugger, its errors on their lines");
    toolBar->addAction(liveSourceAction);
    QMenu* machineMenu = new QMenu(this);
    QAction* portWatchAction = machineMenu->addAction("Ports");
    portWatchAction->setToolTip("Every port the machine decodes, the latched ones with their values (changes lit)");
    QAction* rtcAction = machineMenu->addAction("CMOS clock");
    rtcAction->setToolTip("The clock chip: time, registers A-D and the alarm decoded, every cell edited in place");
    QAction* portEventsAction = machineMenu->addAction("Port events");
    portEventsAction->setToolTip("When did the program read a key, write an AY register, change the border... (time travel)");
    machineMenu->setToolTipsVisible(true);
    machineButton = new QToolButton(this);
    machineButton->setText("Machine \u25BE");
    machineButton->setMenu(machineMenu);
    machineButton->setPopupMode(QToolButton::InstantPopup);
    toolBar->addWidget(machineButton);
    connect(portWatchAction, &QAction::triggered, this, &DebuggerWindow::showPortWatch);
    connect(rtcAction, &QAction::triggered, this, &DebuggerWindow::showRtc);
    connect(portEventsAction, &QAction::triggered, this, &DebuggerWindow::showPortEvents);
    breakpointsAction = new QAction("Breakpoints", this);
    labelsAction = new QAction("Labels", this);
    visualizationAction = new QAction("Visualization", this);
    
    // Add expanding spacer to push management buttons to the right
    QWidget* toolbarSpacer = new QWidget();
    toolbarSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolBar->addWidget(toolbarSpacer);
    
    toolBar->addAction(labelsAction);
    breakpointsAction = toolBar->addAction("Breakpoints");
    toolBar->addAction(visualizationAction);

    connect(continueAction, &QAction::triggered, this, &DebuggerWindow::continueExecution);
    connect(pauseAction, &QAction::triggered, this, &DebuggerWindow::pauseExecution);
    connect(frameStepAction, &QAction::triggered, this, &DebuggerWindow::frameStep);
    connect(waitInterruptAction, &QAction::triggered, this, &DebuggerWindow::runToInterrupt);
    connect(runTStatesAction, &QAction::triggered, this, &DebuggerWindow::runTStates);
    connect(runToScanlineAction, &QAction::triggered, this, &DebuggerWindow::runToScanline);
    connect(runNScanlinesAction, &QAction::triggered, this, &DebuggerWindow::runNScanlines);
    connect(runToPixelAction, &QAction::triggered, this, &DebuggerWindow::runToPixel);
    connect(runToInterruptAction, &QAction::triggered, this, &DebuggerWindow::runToInterrupt);
    connect(resetAction, &QAction::triggered, this, &DebuggerWindow::resetEmulator);
    connect(portOutAction, &QAction::triggered, this, &DebuggerWindow::portOut);
    connect(deviceMemoryAction, &QAction::triggered, this, &DebuggerWindow::showDeviceMemory);
    connect(diskSectorAction, &QAction::triggered, this, &DebuggerWindow::showDiskSector);
    connect(diskFilesAction, &QAction::triggered, this, &DebuggerWindow::showDiskFiles);
    connect(liveSourceAction, &QAction::triggered, this, &DebuggerWindow::showLiveSource);
    connect(_pcHistoryPane, &PcHistoryPane::addressPicked, ui->disassemblerWidget, &DisassemblerWidget::goToAddress);
    connect(this, &DebuggerWindow::readyForChildren, _pcHistoryPane, &PcHistoryPane::refresh);
    connect(labelsAction, &QAction::triggered, this, &DebuggerWindow::showLabelManager);
    connect(breakpointsAction, &QAction::triggered, this, &DebuggerWindow::showBreakpointManager);
    connect(visualizationAction, &QAction::triggered, this, &DebuggerWindow::showVisualizationWindow);

    // Subscribe to events leading to MemoryView changes
    connect(ui->registersWidget, SIGNAL(changeMemoryViewZ80Address(uint16_t)), this,
            SLOT(changeMemoryViewZ80Address(uint16_t)));
    connect(ui->memorypagesWidget, SIGNAL(changeMemoryViewBank(uint8_t)), this, SLOT(changeMemoryViewBank(uint8_t)));
    connect(ui->memorypagesWidget, SIGNAL(changeMemoryViewAddress(uint8_t*, size_t, uint16_t)), this,
            SLOT(changeMemoryViewAddress(uint8_t*, size_t, uint16_t)));
    connect(ui->stackWidget, SIGNAL(changeMemoryViewZ80Address(uint16_t)), this,
            SLOT(changeMemoryViewZ80Address(uint16_t)));

    // Connect register and stack jump to disassembly signals
    connect(ui->registersWidget, SIGNAL(jumpToAddressInDisassembly(uint16_t)), ui->disassemblerWidget,
            SLOT(goToAddress(uint16_t)));
    connect(ui->stackWidget, SIGNAL(jumpToAddressInDisassembly(uint16_t)), ui->disassemblerWidget,
            SLOT(goToAddress(uint16_t)));

    // A register set from the registers pane: the disassembly (a new PC) and the stack follow
    connect(ui->registersWidget, &RegistersWidget::registerEdited, this, [this](const QString&) { updateState(); });

    _paneFocus = new PaneFocus(this, {{tr("Disassembly"), ui->disassemblerWidget, {}},
                                      {tr("Registers"), ui->registersWidget, ui->registersWidget->cursorCells()},
                                      {tr("Memory"), ui->hexView, {}},
                                      {tr("Stack"), ui->stackWidget, ui->stackWidget->cursorCells()}});

    // Inject toolbar on top of other widget lines
    ui->verticalLayout_2->insertWidget(0, toolBar);

    // Speed control widget — inserted below toolbar, with FDC status on the right
    m_speedControl = new SpeedControlWidget(this);
    m_speedControl->setEmulator(_emulator);
    m_speedControl->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* speedRow = new QHBoxLayout();
    speedRow->setContentsMargins(0, 0, 0, 0);
    speedRow->addWidget(m_speedControl);
    speedRow->addStretch(1);
    ui->fdcStatusWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    speedRow->addWidget(ui->fdcStatusWidget);
    ui->verticalLayout_2->insertLayout(1, speedRow);

    // The stop line: which breakpoint stopped the machine, on what, by which condition (gone when it moves on)
    _stopBanner = new QLabel(this);
    _stopBanner->setTextFormat(Qt::RichText);
    _stopBanner->setWordWrap(true);
    _stopBanner->setTextInteractionFlags(Qt::TextBrowserInteraction);
    _stopBanner->setStyleSheet("QLabel { background: #FFF1C2; color: #202020; border: 1px solid #E0B040;"
                               " border-left: 4px solid #D03030; padding: 3px 6px; }");
    _stopBanner->setVisible(false);
    connect(_stopBanner, &QLabel::linkActivated, this, &DebuggerWindow::onStopBannerLink);
    ui->verticalLayout_2->insertWidget(2, _stopBanner);

    _cardStrip = new QLabel(this);
    _cardStrip->setObjectName("debuggerCardStrip");
    _cardStrip->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _cardStrip->setStyleSheet("QLabel { border-left: 4px solid #E0A020; padding: 2px 6px; }");
    _cardStrip->setVisible(false);
    ui->verticalLayout_2->insertWidget(3, _cardStrip);
    // The twin timeline (A5.1): both CPUs on one clock, full width under the card line, while a card is fitted and
    // Debug > Show GS Timeline is on (off by default). Armed only while shown; a click on a block shows that CPU's
    // disassembly there
    _twinTimeline = new TwinTimelineView(this);
    _twinTimeline->setVisible(false);
    ui->verticalLayout_2->insertWidget(4, _twinTimeline);
    connect(_twinTimeline, &TwinTimelineView::cpuTargetRequested, this, [this](DebugCpuId cpu, uint16_t pc) {
        if (selectCpu(cpu))
            ui->disassemblerWidget->goToAddress(pc);
    });
    _liveLine = new CardPanes::LiveLine(
        this, [this]() { return _emulator; },
        // Running: the labels only (no stop to name); the disassembly's marks follow at the stop, as its rows do (a
        // running machine's memory map moves under a reader)
        [this](EmulatorContext* context) { CardPanes::FillLiveLines(cardLines(), context, currentCpu()); });

    // S3 on top of the main registers, S4 over the main memory view and disassembly: thin lines in their groups
    _mainPositionStrip = new QLabel(ui->registersGroup);
    _mainPositionStrip->setObjectName("debuggerMainPositionStrip");
    _mainPositionStrip->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _mainPositionStrip->setWordWrap(true);
    _mainPositionStrip->setToolTip(tr("Where the main CPU stands in its instruction at the card's stop: T of its total, "
                                      "device wait (ZX-DMA), the bus cycle under way, the gap to the card"));
    _mainPositionStrip->setStyleSheet("QLabel { border-left: 4px solid #E0A020; padding: 1px 4px; }");
    _mainPositionStrip->setVisible(false);
    ui->registersGroupLayout->insertWidget(0, _mainPositionStrip);
    const auto banner = [](QWidget* parent, const char* name) {
        auto* label = new QLabel(parent);
        label->setObjectName(name);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setWordWrap(true);
        label->setStyleSheet("QLabel { background: #FFF1C2; color: #202020; border-left: 4px solid #E0A020; padding: 1px 4px; }");
        label->setVisible(false);
        return label;
    };
    _zxDmaMemoryBanner = banner(ui->memoryGroup, "debuggerZxDmaMemoryBanner");
    ui->memoryGroupLayout->insertWidget(0, _zxDmaMemoryBanner);
    _zxDmaDisasmBanner = banner(ui->disasmGroup, "debuggerZxDmaDisasmBanner");
    ui->disasmGroupLayout->insertWidget(0, _zxDmaDisasmBanner);

    // The processor tabs (debuggercpu.h): the main CPU and each sound card CPU fitted, above the panes they retarget;
    // hidden with the main CPU alone
    auto* cpuBar = new QTabBar(this);
    ui->verticalLayout_2->insertWidget(4, cpuBar);
    _cpuTabs = new DebuggerCpuTabs(cpuBar, this);
    _registersTitle = ui->registersGroup->title();
    _stackTitle = ui->stackGroup->title();
    _pagesTitle = ui->pagesGroup->title();
    _memoryTitle = ui->memoryGroup->title();
    _disasmTitle = ui->disasmGroup->title();
    connect(_cpuTabs, &DebuggerCpuTabs::cpuChanged, this, [this](DebugCpuId cpu) {
        retargetPanes();
        if (_cardRun)
            _cardRun->update();
        // The card panes follow the card CPU in front (the GS slot's card or the MultiSound's)
        updateSidePane();
        refreshNextPanes(_emulator && !_emulator->IsPaused());
        // The S3 strip and the ZX-DMA banner belong to the main CPU's views; the card line names the card in front
        if (_emulator && _emulator->IsPaused() && !_emulator->IsDirectStepping())
            if (const Emulator::ContextLease lease = _emulator->LeaseContext())
                updateCardStrip();
        emit cpuChanged(cpu);
    });

    // With a card fitted (gs-debugger TODO P5.4): Run to's card entries, Step other beside the steps, Ctrl+1 / Ctrl+2
    DebuggerCardRun::Hooks cardRunHooks;
    cardRunHooks.before = [this]() {
        clearStopBanner();  // the machine moves on
        _breakpointTriggered = false;
        if (m_speedControl)
            m_speedControl->stop();
    };
    cardRunHooks.notice = [this](const QString& text) { showStopNotice(text); };
    cardRunHooks.after = [this]() {
        updateState();
        emit screenRefreshRequested();
    };
    _cardRun = new DebuggerCardRun(this, _cpuTabs, atomicStepMenu, toolBar, frameStepAction, std::move(cardRunHooks));

    connect(m_speedControl, &SpeedControlWidget::stepped, this, [this]() {
        updateState();
        emit screenRefreshRequested();
    });

    // Synchronize toolbar state when speed widget starts/stops auto-stepping
    connect(m_speedControl, &SpeedControlWidget::runningChanged, this, [this](bool running) {
        // Track speed control state synchronously — this runs BEFORE any queued
        // stateChanged(StatePaused) events arrive via QueuedConnection, avoiding
        // the race where onBindingStateChanged overwrites the toolbar state.
        _speedControlActive = running;

        if (running)
        {
            // Speed widget is auto-stepping: disable Continue/Step, enable Pause
            updateToolbarActions(false, true, false, true, true, true);
        }
        else
        {
            // Speed widget stopped: emulator is paused, enable Continue/Step, disable Pause
            updateToolbarActions(true, false, true, true, true, true);
        }
    });

    // Set hex memory viewer to readonly mode
    ui->hexView->setReadOnly(true);

    // Set up hex viewer
    QHexOptions options = ui->hexView->options();
    options.linelength = 8;    // Display 8 hex bytes per line
    options.addresswidth = 4;  // Address is 4 hex digits [0000-FFFF]
    ui->hexView->setOptions(options);
    ui->hexView->setToolTipProvider([this](qint64 offset) { return memoryToolTip(offset); });
    // The labels and the metadata switched (Debug > Metadata, dbg.metadata_*): the disassembly and the colours again
    connect(&MetadataSettings::Instance(), &MetadataSettings::changed, this, [this]() {
        ui->disassemblerWidget->metadataSwitched();
        paintMemoryMetadata();
    });
    // The kinds the memory markup colours in the view
    _markupLegend = new QLabel(ui->memoryGroup);
    _markupLegend->setTextFormat(Qt::RichText);
    _markupLegend->setWordWrap(true);
    _markupLegend->setVisible(false);
    ui->memoryGroupLayout->addWidget(_markupLegend);

    /// region <Subscribe to events>
    // NOTE: DebuggerWindow is now FULLY DEPENDENT on MainWindow via EmulatorBinding.
    // We do NOT subscribe to ANY global MessageCenter events here!
    //
    // Problem: Global events (NC_EXECUTION_CPU_STEP, etc.)
    // don't carry emulator ID information. When multiple emulators exist, we can't
    // tell which emulator the event is from, leading to race conditions and crashes.
    //
    // Solution: DebuggerWindow receives state via EmulatorBinding signals from MainWindow.
    // Child widgets are connected to DebuggerWindow dispatch signals.
    //
    // The exception: NC_EXECUTION_BREAKPOINT carries the machine's id (BreakpointTriggeredPayload). The observer
    // copies the hit and posts it; the GUI thread keeps it only for the machine this window shows
    QPointer<DebuggerWindow> self(this);
    _breakpointObserver =
        MessageCenter::DefaultMessageCenter().AddObserver(NC_EXECUTION_BREAKPOINT, [self](int, Message* message) {
            auto* payload = message != nullptr ? dynamic_cast<BreakpointTriggeredPayload*>(message->obj) : nullptr;
            if (payload == nullptr)
                return;
            BreakpointHit hit;
            hit.emulatorId = payload->emulatorId.toString();
            hit.id = static_cast<uint16_t>(payload->_payloadNumber);
            hit.address = payload->address;
            hit.kind = payload->kind;
            hit.cpu = payload->cpu;
            hit.cpuPc = payload->cpuPc;
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, hit] {
                    if (self)
                        self->onBreakpointHit(hit);
                },
                Qt::QueuedConnection);
        });

    // The memory markup changed (a mark, a profile, an L2 build: memorymarkup.h): the memory view's colours and the
    // disassembly's data rows follow at once, paused or not
    _markupObserver =
        MessageCenter::DefaultMessageCenter().AddObserver(NC_READOUTS_CHANGED, [self](int, Message* message) {
            auto* payload = message != nullptr ? dynamic_cast<ReadoutsChangedPayload*>(message->obj) : nullptr;
            if (payload == nullptr || payload->area != "markup")
                return;
            const std::string id = payload->emulatorId;
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, id] {
                    if (!self || !self->_emulator || (!id.empty() && id != self->_emulator->GetId()))
                        return;
                    self->paintMemoryMetadata();
                    if (self->_emulator->IsPaused())
                        self->ui->disassemblerWidget->refresh();
                },
                Qt::QueuedConnection);
        });

    // Connect dispatch signals to child widgets (hierarchical pattern)
    connect(this, &DebuggerWindow::readyForChildren, ui->disassemblerWidget, &DisassemblerWidget::refresh);
    connect(this, &DebuggerWindow::readyForChildren, ui->registersWidget, &RegistersWidget::refresh);
    connect(this, &DebuggerWindow::readyForChildren, ui->stackWidget, &StackWidget::refresh);
    connect(this, &DebuggerWindow::readyForChildren, ui->memorypagesWidget, &MemoryPagesWidget::refresh);
    connect(this, &DebuggerWindow::readyForChildren, ui->fdcStatusWidget, &FdcStatusWidget::reset);

    connect(this, &DebuggerWindow::notReadyForChildren, ui->disassemblerWidget, &DisassemblerWidget::reset);
    connect(this, &DebuggerWindow::notReadyForChildren, ui->registersWidget, &RegistersWidget::reset);
    connect(this, &DebuggerWindow::notReadyForChildren, ui->stackWidget, &StackWidget::reset);
    connect(this, &DebuggerWindow::notReadyForChildren, ui->memorypagesWidget, &MemoryPagesWidget::reset);
    connect(this, &DebuggerWindow::notReadyForChildren, ui->fdcStatusWidget, &FdcStatusWidget::reset);

    /// endregion </Subscribe to events>

    // Start with toolbar disabled - will be enabled when emulator is adopted and running
    updateToolbarActions(false, false, false, false, false, false);
}

DebuggerWindow::~DebuggerWindow()
{
    qDebug() << "DebuggerWindow::~DebuggerWindow()";

    // Block all refreshes during shutdown
    _isClosing = true;
    // All other event handling is done via explicit method calls from MainWindow; the breakpoint observer goes here
    MessageCenter::DefaultMessageCenter().RemoveObserverById(NC_EXECUTION_BREAKPOINT, _breakpointObserver);
    MessageCenter::DefaultMessageCenter().RemoveObserverById(NC_READOUTS_CHANGED, _markupObserver);

    delete ui;
}

/// endregion </Constructor / destructors>

void DebuggerWindow::setEmulator(std::shared_ptr<Emulator> emulator)
{
    qDebug() << "DebuggerWindow::setEmulator() - Setting emulator to"
             << (emulator ? QString::fromStdString(emulator->GetId()) : "nullptr");

    _emulator = emulator;

    propagateEmulator();

    if (_emulator)
    {
        qDebug() << "DebuggerWindow::setEmulator() - Loading debugger state";

        // Load debugger state from disk
        loadState();

        qDebug() << "DebuggerWindow::setEmulator() - Checking emulator state";

        // Set toolbar based on actual emulator state
        EmulatorStateEnum state = _emulator->GetState();
        onBindingStateChanged(state);

        // Update widget state if emulator is not actively running
        if (state != StateRun && state != StateResumed)
        {
            qDebug() << "DebuggerWindow::setEmulator() - Updating debugger state (safe)";
            updateState();
        }
        else
        {
            qDebug() << "DebuggerWindow::setEmulator() - Emulator is running, deferring state update until pause/stop";
        }

        qDebug() << "DebuggerWindow::setEmulator() - Emulator setup complete";
    }
    else
    {
        qDebug() << "DebuggerWindow::setEmulator() - No emulator available, disabling all actions";

        // No emulator available, disable all actions
        // (Continue: OFF, Pause: OFF, Step: OFF, Reset: OFF, Breakpoints: OFF, Labels: OFF)
        updateToolbarActions(false, false, false, false, false, false);

        qDebug() << "DebuggerWindow::setEmulator() - Actions disabled, calling reset()";

        // Reset the debugger UI to clean state
        reset();

        qDebug() << "DebuggerWindow::setEmulator() - Reset complete";
    }

    qDebug() << "DebuggerWindow::setEmulator() - Method completed successfully";
}

Emulator* DebuggerWindow::getEmulator()
{
    // Prefer binding if available
    if (m_binding && m_binding->isBound())
    {
        return m_binding->emulator();
    }
    return _emulator.get();
}

void DebuggerWindow::setBinding(EmulatorBinding* binding)
{
    // Disconnect from old binding
    if (m_binding)
    {
        disconnect(m_binding, nullptr, this, nullptr);
    }

    m_binding = binding;

    if (m_binding)
    {
        // Connect to binding signals
        connect(m_binding, &EmulatorBinding::bound, this, &DebuggerWindow::onBindingBound);
        connect(m_binding, &EmulatorBinding::unbound, this, &DebuggerWindow::onBindingUnbound);
        connect(m_binding, &EmulatorBinding::stateChanged, this, &DebuggerWindow::onBindingStateChanged);
        connect(m_binding, &EmulatorBinding::ready, this, &DebuggerWindow::onBindingReady);
        connect(m_binding, &EmulatorBinding::notReady, this, &DebuggerWindow::onBindingNotReady);

        // Connect CPU step complete signal for automation-triggered steps (WebAPI, Python, Lua, CLI)
        // Use updateState() instead of onBindingReady() to ensure setZ80State() is called on widgets
        connect(m_binding, &EmulatorBinding::cpuStepComplete, this, &DebuggerWindow::requestStepUpdate);

        // Connect frame refresh signal so TTD seek / step-back / step-forward
        // (which rebuild CPU + RAM + chipset state in-place via RestoreCheckpoint
        // and post NC_VIDEO_FRAME_REFRESH) refresh the debugger widgets too.
        // EmulatorBinding filters NC_VIDEO_FRAME_REFRESH by emulator ID before
        // emitting this signal, so we only get refreshes for OUR emulator —
        // no risk of cross-instance UI corruption when multiple emulators run.
        // Same handler as cpuStepComplete: updateState() rebuilds registers,
        // disassembler (with new PC), memory pages, stack, and hex view - once per
        // burst (the frame refreshes queued while a step ran arrive together at its
        // stop: one refresh each froze the window for hundreds of ms).
        connect(m_binding, &EmulatorBinding::frameRefresh, this, &DebuggerWindow::requestUpdateState);

        qDebug() << "DebuggerWindow: Connected to EmulatorBinding";

        // If binding already has an emulator, sync state
        if (m_binding->isBound())
        {
            _emulator = m_binding->emulatorShared();
            _emulatorState = m_binding->state();

            propagateEmulator();
            if (m_binding->isReady())
            {
                onBindingReady();
            }
        }
    }
    else
    {
        _emulator = nullptr;

        propagateEmulator();

        reset();
    }
}

void DebuggerWindow::propagateEmulator()
{
    // Every child that keeps the machine follows the debugger's: a removed one is let go here (BUGS.md #11)
    if (m_speedControl)
        m_speedControl->setEmulator(_emulator);
    if (_liveSourceWindow)
        _liveSourceWindow->setEmulator(_emulator);
    if (_visualizationWindow)
        _visualizationWindow->setEmulator(_emulator);
    _pcHistoryPane->setEmulator(_emulator);
    if (_cpuTabs)
        _cpuTabs->setEmulator(_emulator);
    if (_timeTravel)
        _timeTravel->setEmulator(_emulator);
    if (_cardRun)
        _cardRun->setEmulator(_emulator);
    {
        const Emulator::ContextLease lease = _emulator ? _emulator->LeaseContext() : Emulator::ContextLease{};
        updateTwinTimeline(lease.get());
    }
    // Port events holds the machine it searches: another machine (or none) closes it
    if (_portEventsDialog && _portEventsDialog->emulator() != _emulator)
        _portEventsDialog->close();
    updateMachineActions();
}

void DebuggerWindow::updateMachineActions()
{
    // A tool the machine has nothing for is off, its tooltip says why (no empty dialog to open)
    const bool regions = DeviceMemoryDialog::HasRegions(_emulator.get());
    deviceMemoryAction->setEnabled(regions);
    deviceMemoryAction->setToolTip(regions ? "Memory a device owns outside RAM / ROM (Sprinter vram, TS-Conf cram / "
                                             "sfile, sound card RAM): view and edit"
                                           : "This machine has no device memory (memory a device owns outside RAM / "
                                             "ROM: Sprinter vram, TS-Conf cram / sfile, sound card RAM)");
    const bool drives = DiskSectorDialog::HasDrives(_emulator.get());
    diskSectorAction->setEnabled(drives);
    diskSectorAction->setToolTip(drives ? "View and edit a floppy sector's data field (CRC recalculated, the image "
                                          "counts as modified)"
                                        : "This machine has no floppy drives");
    updateSidePane();
}

void DebuggerWindow::onBindingBound()
{
    qDebug() << "DebuggerWindow::onBindingBound()";
    if (m_binding)
    {
        _emulator = m_binding->emulatorShared();
        _emulatorState = m_binding->state();

        propagateEmulator();
        // Delegate to state handler - toolbar enabled based on actual state
        onBindingStateChanged(_emulatorState);
    }
}

void DebuggerWindow::onBindingUnbound()
{
    qDebug() << "DebuggerWindow::onBindingUnbound()";
    _emulator = nullptr;

    propagateEmulator();

    reset();
    emit notReadyForChildren();
}

void DebuggerWindow::onBindingStateChanged(EmulatorStateEnum state)
{
    qDebug() << "DebuggerWindow::onBindingStateChanged(" << getEmulatorStateName(state) << ")";
    _emulatorState = state;

    // Update toolbar based on state
    switch (state)
    {
        case StatePaused:
            if (_speedControlActive)
            {
                // Emulator is paused internally but speed widget is auto-stepping —
                // treat as "running" so Pause remains available from the toolbar.
                // Uses _speedControlActive (set synchronously via runningChanged signal)
                // instead of m_speedControl->isRunning() to avoid race with
                // QueuedConnection state changes that arrive before the timer starts.
                updateToolbarActions(false, true, false, true, true, true);
            }
            else
            {
                // (Continue: ON, Pause: OFF, Step: ON, Reset: ON, Breakpoints: ON, Labels: ON)
                updateToolbarActions(true, false, true, true, true, true);
            }
            break;
        case StateRun:
        case StateResumed:  // StateResumed = running after pause, same as StateRun
            // (Continue: OFF, Pause: ON, Step: OFF, Reset: ON, Breakpoints: ON, Labels: ON). A step paused again
            // before this queued state arrived: the paused state that follows keeps the actions as they are (each
            // action switched on and off relaid out the toolbar and the window at every stop)
            if (_speedControlActive || !_emulator || !_emulator->IsPaused())
                updateToolbarActions(false, true, false, true, true, true);
            // A run of the debugger's own (a card run, a card step) resumes and pauses again before this queued
            // state arrives: the machine paused by then keeps the stop line that run left
            if (!_emulator || !_emulator->IsPaused())
                clearStopBanner();
            break;
        case StateStopped:
        case StateUnknown:
            // (Continue: OFF, Pause: OFF, Step: OFF, Reset: OFF, Breakpoints: OFF, Labels: OFF)
            updateToolbarActions(false, false, false, false, false, false);
            break;
        default:
            break;
    }

    if (m_speedControl)
        m_speedControl->setMachineRunning(state == StateRun || state == StateResumed);

    // Dispatch to children
    emit stateChangedForChildren(state);
}

void DebuggerWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (_cpuTabs)
        _cpuTabs->setActive(true);  // a card in front follows the main CPU's steps again
    updateSidePane();
    if (_liveLine)
        _liveLine->update();  // the card line live while the machine runs
    emit visibilityChanged(true);
}

void DebuggerWindow::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    if (_pcHistoryPane->isRecording())
        _pcHistoryPane->setRecording(false);  // a closed debugger costs the emulation nothing
    if (_cpuTabs)
        _cpuTabs->setActive(false);  // nor does a card it showed
    _nextPanesTimer->stop();  // nor do the Next panes
    if (_liveLine)
        _liveLine->update();  // nor does the card line
    emit visibilityChanged(false);
}

void DebuggerWindow::onBindingReady()
{
    qDebug() << "DebuggerWindow::onBindingReady()";

    // Point the registers widget at the *bound* emulator's Z80 before it refreshes.
    // Its cached pointer may still belong to a previous, already destroyed emulator
    // (ready fires on the new emulator's first pause, before any CPU step refresh).
    if (_cpuTabs)
        _cpuTabs->update();  // the machine is complete now: its card CPUs have tabs
    if (_cardRun)
        _cardRun->update();
    ui->registersWidget->setZ80State(_emulator ? cpuState() : nullptr);

    // Dispatch to children via signal (widgets are connected to readyForChildren)
    emit readyForChildren();
    updateMachineActions();  // the machine is complete now (its cards and drives fitted)
    showMemoryAtPc();
}

void DebuggerWindow::showMemoryAtPc()
{
    // The memory view follows PC (or the register memoryFollow names): its 16 KB page read again (a step changes
    // memory), the PC byte marked; a page picked by hand stays until the next stop. Off: the page stays, read again
    Z80State* state = _emulator && _emulator->IsPaused() ? cpuState() : nullptr;
    if (!state)
        return;
    const Z80Registers& registers = *state;
    std::optional<uint16_t> address;
    if (_memoryFollow == QLatin1String("pc"))
        address = registers.pc;
    else if (_memoryFollow == QLatin1String("sp"))
        address = registers.sp;
    else if (_memoryFollow == QLatin1String("bc"))
        address = registers.bc;
    else if (_memoryFollow == QLatin1String("de"))
        address = registers.de;
    else if (_memoryFollow == QLatin1String("hl"))
        address = registers.hl;
    else if (_memoryFollow == QLatin1String("ix"))
        address = registers.ix;
    else if (_memoryFollow == QLatin1String("iy"))
        address = registers.iy;
    else
        address = memoryCursor();
    if (address)
        changeMemoryViewZ80Address(*address);  // paints the metadata, PC among it
}

namespace
{
/// Matte backgrounds, one per markup kind, the hues spread round the wheel at one lightness (black text stays
/// readable, neighbouring kinds stay apart); none for the unused / untouched filler
QColor MarkupKindColour(analysis::RegionKind kind)
{
    using analysis::RegionKind;
    switch (kind)
    {
        case RegionKind::Code: return {179, 200, 230};
        case RegionKind::Data: return {222, 222, 222};
        case RegionKind::Text: return {235, 199, 168};
        case RegionKind::Font: return {219, 181, 227};
        case RegionKind::Sprite: return {192, 223, 170};
        case RegionKind::Tile: return {173, 220, 204};
        case RegionKind::Screen: return {235, 188, 194};
        case RegionKind::Buffer: return {216, 206, 182};
        case RegionKind::InitTable: return {208, 212, 175};
        case RegionKind::RecordArray: return {163, 219, 224};
        case RegionKind::Variable: return {243, 230, 145};
        case RegionKind::PointerTable: return {200, 190, 218};
        case RegionKind::HandlerTable: return {196, 201, 238};
        case RegionKind::RngState: return {235, 186, 173};
        case RegionKind::MusicData: return {232, 186, 211};
        case RegionKind::Packed: return {195, 189, 182};
        case RegionKind::LevelMap: return {173, 220, 181};
        case RegionKind::Unused:
        case RegionKind::Untouched: return {};
    }
    return {};
}
}  // namespace

std::optional<uint16_t> DebuggerWindow::memoryViewBase() const
{
    // A card's tab: the card CPU's 16 KB window shown
    if (IsCardCpu(currentCpu()))
        return _emulator ? _cardMemoryBase : std::nullopt;
    // The view shows one 16 KB page: the CPU window mapping it now places the markup (none: not mapped)
    Memory* memory = _emulator ? _emulator->GetMemory() : nullptr;
    if (!memory)
        return std::nullopt;
    for (uint8_t bank = 0; bank < 4; bank++)
        if (memory->GetPhysicalOffsetForZ80Bank(bank) == _curPageOffset)
            return static_cast<uint16_t>(bank * 0x4000);
    return std::nullopt;
}

QString DebuggerWindow::memoryToolTip(qint64 offset)
{
    const std::optional<uint16_t> base = memoryViewBase();
    Memory* memory = _emulator ? _emulator->GetMemory() : nullptr;
    if (!memory || offset < 0 || offset > 0x3FFF)
        return {};
    if (!base)
        return tr("Page offset $%1 (the page is not mapped in the CPU view)")
            .arg(static_cast<int>(offset), 4, 16, QLatin1Char('0'))
            .toUpper();
    const auto address = static_cast<uint16_t>(*base + offset);
    const auto hex = [](unsigned value, int digits) {
        return QString("%1").arg(value, digits, 16, QLatin1Char('0')).toUpper();
    };
    const DebugCpuId cpu = currentCpu();
    const Emulator::ContextLease lease = _emulator->LeaseContext();
    EmulatorContext* context = lease.get();
    if (!context)
        return {};
    const auto read = [memory, context, cpu](uint16_t at) {
        return IsCardCpu(cpu) ? debuggercpu::Peek(context, cpu, at) : memory->DirectReadFromZ80Memory(at);
    };
    const auto escaped = [](const std::string& text) { return QString::fromStdString(text).toHtmlEscaped(); };

    // The cell: its address, the byte and the word from it
    const uint8_t byte = read(address);
    const unsigned word = byte | (read(static_cast<uint16_t>(address + 1)) << 8);
    QString tip = QString("<b>$%1</b>&nbsp; #%2 = %3").arg(hex(address, 4), hex(byte, 2)).arg(byte);
    if (byte >= 0x20 && byte < 0x7F)
        tip += QString(" '%1'").arg(QString(QChar(byte)).toHtmlEscaped());
    tip += QString("&nbsp; word #%1 = %2").arg(hex(word, 4)).arg(word);

    // The label at the cell or the nearest one before it (from `from` on): the CPU's own labels (a card's are its
    // firmware symbols), never another CPU's
    LabelManager* labels = _emulator->GetDebugManager() &&
                                   MetadataSettings::Instance().Uses(MetadataSettings::Switch::Labels)
                               ? _emulator->GetDebugManager()->GetLabelManager(cpu)
                               : nullptr;
    std::string labelComment;
    const auto addLabel = [&](uint16_t from) {
        if (!labels)
            return;
        std::shared_ptr<Label> nearest;
        for (const auto& label : labels->GetLabelsInRange(from, address))
            if (label->address <= address && (!nearest || label->address >= nearest->address) &&
                labels->GetLabelByZ80Address(label->address) == label)
                nearest = label;
        if (!nearest)
            return;
        tip += "<br><b>" + escaped(nearest->name) + "</b>";
        if (nearest->address != address)
            tip += QString("+%1").arg(address - nearest->address);
        if (!nearest->comment.empty())
            tip += " - " + escaped(nearest->comment);
        labelComment = nearest->comment;
    };

    // A card's 64 KB: the cell, the card's label and PC (the markup is the main CPU's: none here)
    if (IsCardCpu(cpu))
    {
        addLabel(static_cast<uint16_t>(std::max(0, address - 0xFF)));
        tip += QString("<br>%1, %2")
                   .arg(debuggercpu::Title(context, cpu),
                        debuggercpu::CardWindowName(context, cpu, static_cast<uint8_t>(address >> 14)));
        Z80Registers card{};
        if (_emulator->IsPaused() && debuggercpu::Registers(context, cpu, card) && card.pc == address)
            tip += "<br><b>PC</b>";
        return "<p style='white-space:nowrap'>" + tip + "</p>";
    }

    // The metadata's notes off: the cell and its label only
    markup::MemoryMarkup* markup = _emulator->GetDebugManager() &&
                                           MetadataSettings::Instance().Uses(MetadataSettings::Switch::Notes)
                                       ? _emulator->GetDebugManager()->GetMemoryMarkup()
                                       : nullptr;
    // The block holding the cell: the markup's spans are cut at its anchors (instruction starts), so the
    // neighbours of the same kind, title and layer on the page join into one
    std::optional<markup::Span> span;
    if (markup)
    {
        const std::vector<markup::Span> spans = markup->Ranges(*base, static_cast<uint16_t>(*base + 0x3FFF));
        const auto same = [](const markup::Span& a, const markup::Span& b) {
            return a.kind == b.kind && a.layer == b.layer && a.title == b.title;
        };
        for (size_t i = 0; i < spans.size(); i++)
            if (spans[i].lo <= address && address <= spans[i].hi)
            {
                span = spans[i];
                for (size_t j = i; j > 0 && spans[j - 1].hi + 1 == spans[j].lo && same(spans[j - 1], *span); j--)
                    span->lo = spans[j - 1].lo;
                for (size_t j = i + 1; j < spans.size() && spans[j].lo == spans[j - 1].hi + 1 && same(spans[j], *span);
                     j++)
                    span->hi = spans[j].hi;
                break;
            }
    }
    // The label at the cell or the nearest one before it (inside the block when there is one): the variable's name
    addLabel(span ? span->lo : static_cast<uint16_t>(std::max(0, address - 0xFF)));
    // The block: its kind, extent, the cell's place in it, the layer it comes from, its title; a small variable's value
    if (span)
    {
        const unsigned size = span->hi - span->lo + 1u;
        const QColor colour = MarkupKindColour(span->kind);
        tip += QString("<br><span style='background:%1'>&nbsp;%2&nbsp;</span> $%3-$%4, %5 byte(s), +%6 [%7]")
                   .arg(colour.isValid() ? colour.name() : QString("transparent"),
                        analysis::RegionKindName(span->kind), hex(span->lo, 4), hex(span->hi, 4))
                   .arg(size)
                   .arg(address - span->lo)
                   .arg(escaped(span->source.empty() ? markup::LayerName(span->layer) : span->source));
        if (span->kind == analysis::RegionKind::Variable && size <= 4)
        {
            unsigned value = 0;
            for (unsigned i = size; i-- > 0;)
                value = (value << 8) | read(static_cast<uint16_t>(span->lo + i));
            tip += QString("<br>value #%1 = %2").arg(hex(value, static_cast<int>(size) * 2)).arg(value);
        }
        if (!span->title.empty())
            tip += "<br>" + escaped(span->title);
    }
    // The comments on the cell (one the label already carries is not repeated)
    if (markup)
        for (const markup::CommentAt& comment : markup->Comments(address, address))
            if (comment.text != labelComment)
                tip += "<br><i>; " + escaped(comment.text) + "</i>";
    if (_emulator->IsPaused() && _emulator->GetZ80State() && _emulator->GetZ80State()->Z80Registers::pc == address)
        tip += "<br><b>PC</b>";
    return "<p style='white-space:nowrap'>" + tip + "</p>";
}

void DebuggerWindow::paintMemoryMetadata()
{
    QHexMetadata* metadata = ui->hexView->getMetadata();
    Memory* memory = _emulator ? _emulator->GetMemory() : nullptr;
    if (!metadata || !memory)
        return;
    metadata->clear();
    const std::optional<uint16_t> base = memoryViewBase();

    std::set<analysis::RegionKind> shown;
    const MetadataSettings& settings = MetadataSettings::Instance();
    // The markup is the main CPU's: none on a card's tab
    markup::MemoryMarkup* markup = _emulator->GetDebugManager() && !IsCardCpu(currentCpu())
                                       ? _emulator->GetDebugManager()->GetMemoryMarkup()
                                       : nullptr;
    if (markup && base)
    {
        // The metadata's colours, its comments: each switched apart (Debug > Metadata)
        const bool colours = settings.Uses(MetadataSettings::Switch::Colours);
        for (const markup::Span& span : colours ? markup->Ranges(*base, static_cast<uint16_t>(*base + 0x3FFF))
                                                : std::vector<markup::Span>{})
        {
            const QColor colour = MarkupKindColour(span.kind);
            if (!colour.isValid())
                continue;
            // The tooltip is memoryToolTip's (the cell, its label, block, value and comments)
            metadata->setMetadata(span.lo - *base, span.hi - *base + 1, QColor(), colour, QString());
            shown.insert(span.kind);
        }
        if (settings.Uses(MetadataSettings::Switch::Notes))
            for (const markup::CommentAt& comment : markup->Comments(*base, static_cast<uint16_t>(*base + 0x3FFF)))
                metadata->setComment(comment.address - *base, comment.address - *base + 1,
                                 QString::fromStdString(comment.text));
    }
    if (Z80State* state = base && _emulator->IsPaused() ? cpuState() : nullptr)
    {
        const uint16_t pc = state->Z80Registers::pc;
        if ((pc & 0xC000) == *base)
            metadata->setMetadata(pc & 0x3FFF, (pc & 0x3FFF) + 1, Qt::black, QColor(255, 255, 140), tr("PC"));
    }

    if (_markupLegend)
    {
        QString legend;
        for (analysis::RegionKind kind : shown)
            legend += QString("<span style='background:%1'>&nbsp;%2&nbsp;</span> ")
                          .arg(MarkupKindColour(kind).name(), analysis::RegionKindName(kind));
        _markupLegend->setText(legend);
        _markupLegend->setVisible(!shown.empty());
    }
    // The view repaints what the metadata changed itself (QHexMetadata::changed)
}

void DebuggerWindow::onBindingNotReady()
{
    qDebug() << "DebuggerWindow::onBindingNotReady()";

    // Clear hexView (not connected to signal)
    ui->hexView->reset();

    // Dispatch to children via signal (widgets are connected to notReadyForChildren)
    emit notReadyForChildren();
}

void DebuggerWindow::reset()
{
    ui->registersWidget->setZ80State(nullptr);  // Detach from the (possibly destroyed) emulator
    ui->registersWidget->reset();
    ui->hexView->reset();

    QHexOptions options = ui->hexView->options();
    options.linelength = 8;
    options.addresswidth = 4;
    options.flags = QHexFlags::HSeparator | QHexFlags::VSeparator;
    ui->hexView->setOptions(options);

    ui->memorypagesWidget->reset();
    ui->stackWidget->reset();
    ui->disassemblerWidget->reset();  // Clear disassembler content
    ui->fdcStatusWidget->reset();     // Re-seed FDC status strip from the current binding

    // Only update state if we have an emulator
    if (_emulator)
    {
        updateState();
    }
}

/// region <Helper methods>

void DebuggerWindow::clearInterruptBreakpoints()
{
    if (!_emulator)
    {
        return;
    }

    BreakpointManager* breakpointManager = _emulator->GetDebugManager()->GetBreakpointsManager();
    if (!breakpointManager)
    {
        return;
    }

    // Remove all breakpoints in our IM1 and IM2 groups
    breakpointManager->RemoveBreakpointGroup(IM1_BREAKPOINT_GROUP);
    breakpointManager->RemoveBreakpointGroup(IM2_BREAKPOINT_GROUP);
    qDebug() << "Cleared all interrupt breakpoints";

    _waitingForInterrupt = false;
}

void DebuggerWindow::requestUpdateState()
{
    if (_updatePending)
        return;
    _updatePending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (_updatePending)  // an updateState meanwhile did it
                updateState();
        },
        Qt::QueuedConnection);
}

void DebuggerWindow::requestStepUpdate()
{
    if (!_updatePending && !_refreshedMark.empty() && stateMark() == _refreshedMark)
        return;  // the panes show this position: the step was this window's, refreshed when it ended
    requestUpdateState();
}

std::vector<uint64_t> DebuggerWindow::stateMark() const
{
    std::vector<uint64_t> mark;
    const Emulator::ContextLease lease = _emulator ? _emulator->LeaseContext() : Emulator::ContextLease{};
    EmulatorContext* context = lease.get();
    Z80State* z80 = _emulator ? _emulator->GetZ80State() : nullptr;
    if (!context || !z80)
        return mark;
    mark.push_back(context->emulatorState.frame_counter);
    mark.push_back(z80->t);
    mark.push_back(z80->Z80Registers::pc);
    if (context->pMemory)
        for (uint8_t bank = 0; bank < 4; ++bank)  // a reset or a port write maps other pages at the same PC
            mark.push_back(context->pMemory->GetPageForBank(bank));
    for (const DebugCpuId cpu : debuggercpu::Fitted(context))
    {
        Z80Registers registers{};
        if (cpu != DebugCpuId::Main && debuggercpu::Registers(context, cpu, registers))
        {
            mark.push_back(registers.pc);
            mark.push_back(registers.sp);
            mark.push_back(registers.af);
        }
    }
    return mark;
}

void DebuggerWindow::updateState()
{
    _updatePending = false;
    _refreshedMark.clear();
    // Block refreshes during shutdown to prevent crash
    if (_isClosing)
    {
        return;
    }

    // A refresh queued by a step's end (cpuStepComplete) or a frame can run while the machine is being removed (an
    // automation 'destroy' right after a 'run_frames'): its memory is freed under the disassembler (seen as a SIGSEGV
    // in Z80Disassembler with a null Memory). The lease keeps the removal from freeing anything until this refresh
    // ends, and is refused once the removal has begun
    Emulator::ContextLease lease;
    if (_emulator)
    {
        lease = _emulator->LeaseContext();
        if (!lease)
            return;
    }

    // Skip heavy UI updates while emulator is running to avoid race conditions
    // and excessive CPU usage (frameRefresh fires at 50fps during recording)
    if (_emulator && !_emulator->IsPaused())
    {
        return;
    }
    // Automation is stepping the machine on another thread (RunNFrames, ...): its memory map changes under
    // a reader (this crashed in the disassembler and the stack view). The end of the stepping refreshes
    if (_emulator && _emulator->IsDirectStepping())
    {
        return;
    }

    if (_emulator)
    {
        _refreshedMark = stateMark();
        // A stop of a card's breakpoint or step brings its tab to the front, once per stop; a card fitted since gets
        // its tab (retargetPanes refreshes the panes when the CPU in front changes)
        if (_cpuTabs)
        {
            _cpuTabs->update();
            _cpuTabs->followStop();
        }
        if (_cardRun)
            _cardRun->update();  // a card fitted or removed: its entries show or hide
        Z80State* state = cpuState();

        // Refresh registers widget
        ui->registersWidget->setZ80State(state);
        ui->registersWidget->refresh();

        // Update disassembler widget: it follows PC itself (the view stays while PC is inside its margins)
        ui->disassemblerWidget->refresh();

        // Update memory banks widget
        ui->memorypagesWidget->refresh();

        // Update stack widget
        ui->stackWidget->refresh();

        _pcHistoryPane->refresh();
        updateSidePane();  // a model switch keeps the machine: the Next panes follow it
        refreshNextPanes(false);
        updateCardStrip();
        showMemoryAtPc();
    }
    else
    {
        // No emulator available, disable all actions
        // (Continue: OFF, Pause: OFF, Step: OFF, Reset: OFF, Breakpoints: OFF, Labels: OFF)
        updateToolbarActions(false, false, false, false, false, false);

        // Update disassembler widget to show detached state
        ui->disassemblerWidget->refresh();
    }
}

///
/// \brief DebuggerWindow::loadState
/// Loads up debugger state (including breakpoints)
void DebuggerWindow::loadState()
{
    DebugManager& dbgManager = *_emulator->GetDebugManager();
    BreakpointManager& brkManager = *_emulator->GetBreakpointManager();

    // Note: debug instrumentation (DebugOn) is NOT switched on here. MainWindow
    // enables it only while this window is visible, so a hidden debugger costs
    // the emulator nothing (fast memory interface, no breakpoint dispatch).

    /// <Test>
    // brkManager.AddExecutionBreakpoint(0x272E);  // ROM128K::$272E - MENU_MOVE_UP
    // brkManager.AddExecutionBreakpoint(0x2731);  // ROM128K::$2731 - MENU_MOVE_DOWN

    // brkManager.AddExecutionBreakpoint(0x37A7);  // ROM128K::$37A7 - MENU_MOVE_UP
    // brkManager.AddExecutionBreakpoint(0x37B6);  // ROM128K::$37B6 - MENU_MOVE_DOWN

    // brkManager.AddExecutionBreakpoint(0x38A2);    // ROM48K:$38A2
    /// </Test>
}

///
/// \brief DebuggerWindow::saveState
/// Persists debugger state (including breakpoints)
void DebuggerWindow::saveState()
{
    // TODO: Implement state persistence
}

///
/// \brief DebuggerWindow::updateToolbarActions
/// Updates the state of all toolbar actions based on emulator state
/// \param canContinue - Enable/disable Continue action
/// \param canPause - Enable/disable Pause action
/// \param canStep - Enable/disable Step actions (Step In, Step Out, etc.)
/// \param canReset - Enable/disable Reset action
/// \param canManageBreakpoints - Enable/disable Breakpoints action
void DebuggerWindow::updateToolbarActions(bool canContinue, bool canPause, bool canStep, bool canReset,
                                          bool canManageBreakpoints, bool canManageLabels)
{


    // Defensive checks - ensure all actions exist before accessing them
    if (!continueAction || !pauseAction || !resetAction || !stepInAction || !stepOverAction || !stepOutAction ||
        !frameStepAction || !waitInterruptAction || !breakpointsAction || !labelsAction)
    {
        qWarning() << "DebuggerWindow::updateToolbarActions - One or more actions are null!";
        return;
    }

    // Update main execution control actions
    continueAction->setEnabled(canContinue);
    pauseAction->setEnabled(canPause);
    resetAction->setEnabled(canReset);

    // Update stepping actions
    stepInAction->setEnabled(canStep);
    stepOverAction->setEnabled(canStep);
    stepOutAction->setEnabled(canStep);
    frameStepAction->setEnabled(canStep);
    waitInterruptAction->setEnabled(canStep);
    if (_cardRun)
        _cardRun->setEnabled(canStep);

    // Update breakpoint management
    breakpointsAction->setEnabled(canManageBreakpoints);
    labelsAction->setEnabled(canManageLabels);


}

/// endregion </Helper methods>

/// region <QT Helper methods>

/// Dispatch callback execution in QT main thread (GUI rendering)
/// @param callback
void DebuggerWindow::dispatchToMainThread(std::function<void()> callback)
{
    QThread* mainThread = qApp->thread();
    QThread* currentThread = QThread::currentThread();

    if (currentThread == mainThread)
    {
        // Direct execution - check closing flag
        if (!_isClosing)
        {
            callback();
        }
    }
    else
    {
        // Cross-thread dispatch - use QPointer to guard against object destruction
        QPointer<DebuggerWindow> guard(this);
        QTimer* timer = new QTimer();
        timer->moveToThread(qApp->thread());
        timer->setSingleShot(true);

        // This lambda will be called from main thread
        QObject::connect(timer, &QTimer::timeout, [=]() {
            // Check if DebuggerWindow still exists before executing callback
            if (guard && !guard->_isClosing)
            {
                try
                {
                    callback();
                }
                catch (...)
                {
                    // Just to prevent main thread from crashing
                }
            }

            timer->deleteLater();
        });

        // Schedule lambda execution during very next context switching
        QMetaObject::invokeMethod(timer, "start", Qt::QueuedConnection, Q_ARG(int, 0));
    }
}
/// endregion <QT Helper methods>

/// region <Event handlers / Slots>

void DebuggerWindow::handleEmulatorStateChanged(int id, Message* message)
{
    if (message == nullptr || message->obj == nullptr)
        return;

    SimpleNumberPayload* payload = static_cast<SimpleNumberPayload*>(message->obj);
    EmulatorStateEnum newState = static_cast<EmulatorStateEnum>(payload->_payloadNumber);

    // NOTE: State change events are broadcast globally by all emulators
    // We must verify the state change is from OUR tracked emulator before reacting
    // If we don't have an emulator, ignore all state changes
    if (!_emulator)
    {
        return;
    }

    // Verify this state change is from OUR emulator by checking its actual state
    // (since messages don't carry emulator ID, we can't tell which emulator it's from)
    if (_emulator->GetState() != newState)
    {
        // State change is from a different emulator, ignore it
        return;
    }

    _emulatorState = newState;
    qDebug() << "DebuggerWindow::handleEmulatorStateChanged(" << getEmulatorStateName(_emulatorState) << ")";

    dispatchToMainThread([this]() {
        switch (_emulatorState)
        {
            case StateUnknown:
            case StateStopped: {
                // When emulator is stopped:
                // (Continue: OFF, Pause: OFF, Step: OFF, Reset: OFF, Breakpoints: OFF, Labels: OFF)
                updateToolbarActions(false, false, false, false, false, false);

                // Emulator already stopped working.
                // Time to disable all rendering activities and set controls to initial inactive state
                _emulator = nullptr;

                propagateEmulator();

                // Don't call reset() here since emulator is now null
                // Just clear the UI manually without trying to read emulator state
                ui->registersWidget->reset();
                ui->hexView->reset();

                QHexOptions options = ui->hexView->options();
                options.linelength = 8;
                options.addresswidth = 4;
                options.flags = QHexFlags::HSeparator | QHexFlags::VSeparator;
                ui->hexView->setOptions(options);

                ui->memorypagesWidget->reset();
                ui->stackWidget->reset();

                // Don't call updateState() since emulator is null
                break;
            }

            case StateInitialized:
            default:
                // When emulator is initialized:
                // (Continue: OFF, Pause: ON, Step: OFF, Reset: OFF, Breakpoints: ON, Labels: ON)
                updateToolbarActions(false, true, false, false, true, true);
                updateState();  // Safe to update when initialized
                break;

            case StateRun:
            case StateResumed:
                // When emulator is running:
                // (Continue: OFF, Pause: ON, Step: OFF, Reset: ON, Breakpoints: ON)
                updateToolbarActions(false, true, false, true, true, true);
                // DO NOT call updateState() while running - race condition!
                break;

            case StatePaused:
                // When emulator is paused:
                // (Continue: ON, Pause: OFF, Step: ON, Reset: ON, Breakpoints: ON, Labels: ON)
                updateToolbarActions(true, false, true, true, true, true);
                requestStepUpdate();  // Safe to update when paused; once per position
                break;
        }
    });
}

void DebuggerWindow::onBreakpointHit(const BreakpointHit& hit)
{
    if (_isClosing || !_emulator || hit.emulatorId != _emulator->GetId())
        return;

    const uint16_t breakpointID = hit.id;
    // The breakpoint's own CPU: a card's breakpoints are in the card's manager
    DebugCpuId hitCpu = DebugCpuId::Main;
    DebugManager::ParseCpuName(hit.cpu, hitCpu);
    BreakpointManager* bpManager = _emulator->GetDebugManager()->GetBreakpointsManager(hitCpu);
    if (!bpManager)
    {
        return;
    }

    // A copy of the breakpoint with that ID
    const BreakpointSnapshot breakpoint = bpManager->GetBreakpointById(breakpointID);
    if (!breakpoint)
    {
        return;
    }

    // Handle interrupt breakpoints if we're waiting for an interrupt
    if (_waitingForInterrupt)
    {
        // For IM2, we might hit a vector table read breakpoint first
        if (breakpoint->type == BRK_MEMORY && (breakpoint->memoryType & BRK_MEM_READ))
        {
            EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;
            if (!context || !context->pCore)
                return;
            Memory* memory = context->pMemory;
            Z80* z80 = context->pCore->GetZ80();

            // This is a vector table read breakpoint for IM2
            // We need to set an execution breakpoint at the handler address
            if (z80 && z80->im == 2)
            {
                // Read the vector from memory
                uint8_t lsb = memory->DirectReadFromZ80Memory(breakpoint->z80address);
                uint8_t msb = memory->DirectReadFromZ80Memory(breakpoint->z80address + 1);
                uint16_t handlerAddress = (msb << 8) | lsb;

                // Add execution breakpoint at the handler address
                bpManager->AddExecutionBreakpoint(handlerAddress);

                // Continue execution until we hit the handler
                continueExecution();
                return;
            }
        }
        // This is the actual interrupt handler breakpoint
        else if (breakpoint->type == BRK_MEMORY && (breakpoint->memoryType & BRK_MEM_EXECUTE))
        {
            // We've hit our interrupt handler breakpoint
            _waitingForInterrupt = false;

            // Clear all interrupt breakpoints (both IM1 and IM2)
            clearInterruptBreakpoints();

            // Pause the emulator
            _breakpointTriggered = true;
            _emulator->Pause(execution::Requester{execution::Origin::Gui, {}}, "debugger");

            // Update the UI
            updateState();
            return;
        }
    }

    // Handle step over/out breakpoints
    if (breakpoint->note == STEP_OVER_NOTE)
    {
        // Step-over breakpoints are handled by core Emulator::StepOver() lambda
        // No action needed here - just let UI update proceed
    }
    else if (breakpoint->note == STEP_OUT_NOTE)
    {
        _inStepOutOperation = false;
        bpManager->RemoveBreakpointByID(breakpointID);
        _stepOutBreakpointID = BRK_INVALID;
    }

    // Stop speed control auto-run on breakpoint hit
    if (m_speedControl)
    {
        m_speedControl->stop();
        m_speedControl->setMachineRunning(false);
    }

    // The user's breakpoints speak; the step traps and the owners' (BASIC typer, adapters) stay silent
    if (BreakpointManager::IsUserBreakpoint(*breakpoint) && !breakpoint->hidden)
    {
        _stopBreakpointId = breakpointID;
        _stopBreakpointCpu = hitCpu;
        _stopBanner->setText(BreakpointStopLine(*breakpoint, hit));
        _stopBanner->setVisible(true);
    }

    // When a breakpoint is hit:
    // (Continue: ON, Pause: OFF, Step: ON, Reset: ON, Breakpoints: ON, Labels: ON)
    updateToolbarActions(true, false, true, true, true, true);
    // A step out or over that stopped at once was refreshed by the click already: once per position
    requestStepUpdate();
}

void DebuggerWindow::showStopNotice(const QString& text)
{
    if (!_stopBanner || text.isEmpty())
        return;
    _stopBreakpointId = BRK_INVALID;
    _stopBanner->setText(text.toHtmlEscaped());
    _stopBanner->setVisible(true);
}

void DebuggerWindow::clearStopBanner()
{
    _stopBreakpointId = BRK_INVALID;
    if (_stopBanner)
        _stopBanner->setVisible(false);
    // The card lines stay: the next stop's refresh or the live line (running, 4 Hz) fills them and shows or hides
    // each (CardPanes::FillLines). Hidden here, a step over or out hid them and showed them again at its stop: the
    // window was laid out twice and repainted whole at every such stop
}

// Called by a stop's refresh (updateState holds the context lease)
void DebuggerWindow::updateCardStrip()
{
    if (!_cardStrip)
        return;
    EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;  // lifetime-ok: under the caller's lease
    Emulator::DebugStop stop;  // named: g++ 14 crashes on a temporary of it (z80mcycles.h)
    if (_emulator)
        stop = _emulator->LastStop();
    if (CardPanes::FillLines(cardLines(), context, stop, currentCpu(), false))
        ui->disassemblerWidget->setRunTimeRange(0x0000, 0x3FFF,
                                                tr("ZX-DMA Divert: at run time the CPU reads card RAM here, not the host ROM shown"));
    else
        ui->disassemblerWidget->clearRunTimeRange();
    updateTwinTimeline(context);
}

// Shown while the machine has a card CPU (hidden, it releases its lease); at a stop it reads the paused detail. The
// caller holds a lease on `context` (null: none)
void DebuggerWindow::updateTwinTimeline(EmulatorContext* context)
{
    if (!_twinTimeline)
        return;
    // Shown only with Debug > Show GS Timeline on as well (opt-in, off by default): off, hidden, nothing read or armed
    const bool fitted = _emulator && context && CardPanes::Fitted(context);
    const DebugCpuId cpu = currentCpu();
    _twinTimeline->follow(fitted ? _emulator : nullptr, IsCardCpu(cpu) ? cpu : DebugCpuId::Main);
}

void DebuggerWindow::onStopBannerLink(const QString& link)
{
    if (!_emulator)
        return;
    if (link == "edit" && _stopBreakpointId != BRK_INVALID)
    {
        BreakpointManager* manager = _emulator->GetDebugManager()->GetBreakpointsManager(_stopBreakpointCpu);
        if (!manager || !manager->GetBreakpointById(_stopBreakpointId))
        {
            clearStopBanner();  // removed meanwhile
            return;
        }
        BreakpointEditor editor(_emulator, BreakpointEditor::Edit, _stopBreakpointId, this, _stopBreakpointCpu);
        editor.exec();
        updateState();
    }
    else if (link == "list")
        showBreakpointManager();
}

void DebuggerWindow::handleCPUStepMessage(int id, Message* message)
{
    qDebug() << "DebuggerWindow::handleCPUStepMessage()";

    if (_emulator && _emulator->IsPaused())
    {
        // Update debugger state in the main thread
        dispatchToMainThread([this]() { requestStepUpdate(); });
    }
}

void DebuggerWindow::handleLabelChanged(int id, Message* message)
{
    qDebug() << "DebuggerWindow::handleLabelChanged() - Refreshing disassembler view due to label changes";

    // Forward the refresh to the disassembler widget on the main thread
    dispatchToMainThread([this]() { ui->disassemblerWidget->refresh(); });
}

void DebuggerWindow::continueExecution()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::continueExecution()";

    _breakpointTriggered = false;

    // Stop speed control auto-run when user manually continues
    if (m_speedControl)
        m_speedControl->stop();

    if (_emulator && _emulator->IsPaused())
    {
        _emulator->Resume(execution::Requester{execution::Origin::Gui, {}});

        // When emulator is running:
        // (Continue: OFF, Pause: ON, Step: OFF, Reset: ON, Breakpoints: ON). A machine stopped again already (a step
        // out of a short routine) keeps them: switched off and on, they relaid out the toolbar at that stop
        if (!_emulator->IsPaused())
            updateToolbarActions(false, true, false, true, true, true);

        // Force immediate update of the disassembler widget state (a machine already stopped again, a step out of
        // a short routine, gets the whole refresh below)
        if (!_emulator->IsPaused())
            ui->disassemblerWidget->refresh();

        updateState();
    }
}

void DebuggerWindow::pauseExecution()
{
    qDebug() << "DebuggerWindow::pauseExecution()";

    // Stop speed control auto-run when user manually pauses
    if (m_speedControl)
        m_speedControl->stop();

    if (_emulator && _emulator->IsRunning() && !_emulator->IsPaused())
    {
        _emulator->Pause(execution::Requester{execution::Origin::Gui, {}}, "debugger");
        _emulator->DebugOn();

        // When emulator is paused:
        // (Continue: ON, Pause: OFF, Step: ON, Reset: ON, Breakpoints: ON)
        updateToolbarActions(true, false, true, true, true, true);

        updateState();
    }
}

void DebuggerWindow::stepIn()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::stepIn()";

    _breakpointTriggered = false;

    // Stop speed control auto-run when user manually steps
    if (m_speedControl)
        m_speedControl->stop();

    // A card's tab: the card's step (in the recorded past: one card instruction forward through the history)
    if (cardStep("in"))
        return;

    if (_emulator)
    {
        // Execute single Z80 command (Step execution does not trigger any breakpoints)
        bool skipBreakpoints = true;
        _emulator->RunSingleCPUCycle(skipBreakpoints);

        updateState();
    }
}

void DebuggerWindow::stepOver()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::stepOver()";

    _breakpointTriggered = false;

    // Stop speed control auto-run when user manually steps
    if (m_speedControl)
        m_speedControl->stop();

    if (!_emulator)
        return;
    if (cardStep("over"))
        return;

    // Use the new core Emulator::StepOver() method
    // Note: For step-in fallback (non-call instructions), this executes synchronously
    // and we need to update UI. For actual step-over (call instructions), the UI
    // will also update via breakpoint notification, but updating here is harmless.
    _emulator->StepOver();

    // Always update UI - handles both step-in fallback and ensures immediate feedback
    updateState();
}

void DebuggerWindow::stepOut()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::stepOut()";

    _breakpointTriggered = false;

    if (cardStep("out"))
        return;

    if (_emulator)
    {
        // 1. Read the return address from the stack
        Memory* memory = _emulator->GetMemory();
        Z80State* z80 = _emulator->GetZ80State();
        uint16_t sp = static_cast<uint16_t>(z80->Z80Registers::sp);

        // Read the return address from the stack (first word on the stack)
        uint8_t loByte = memory->DirectReadFromZ80Memory(sp);
        uint8_t hiByte = memory->DirectReadFromZ80Memory(sp + 1);
        uint16_t returnAddress = (hiByte << 8) | loByte;

        qDebug() << "Step Out: Return address found at"
                 << QString("0x%1").arg(returnAddress, 4, 16, QLatin1Char('0')).toUpper();

        // 2. Set a temporary breakpoint at the return address
        BreakpointManager* breakpointManager = _emulator->GetBreakpointManager();

        // Create a breakpoint descriptor with the note field already set
        BreakpointDescriptor* bpDesc = new BreakpointDescriptor();
        bpDesc->type = BreakpointTypeEnum::BRK_MEMORY;
        bpDesc->memoryType = BRK_MEM_EXECUTE;
        bpDesc->z80address = returnAddress;
        bpDesc->note = STEP_OUT_NOTE;
        bpDesc->hidden = true;

        // Add the breakpoint
        _stepOutBreakpointID = breakpointManager->AddBreakpoint(bpDesc);

        // Set its group if successfully added
        if (_stepOutBreakpointID != BRK_INVALID)
        {
            breakpointManager->SetBreakpointGroup(_stepOutBreakpointID, TEMP_BREAKPOINT_GROUP);
        }

        if (_stepOutBreakpointID != BRK_INVALID)
        {
            // Set flag to indicate we're in a step-out operation
            _inStepOutOperation = true;

            qDebug() << "Step Out: Successfully set breakpoint ID:" << _stepOutBreakpointID
                     << "at address:" << QString("0x%1").arg(returnAddress, 4, 16, QLatin1Char('0')).toUpper();

            // 3. Continue execution until the breakpoint is hit
            continueExecution();
        }
        else
        {
            qDebug() << "Step Out: Failed to set breakpoint at return address:"
                     << QString("0x%1").arg(returnAddress, 4, 16, QLatin1Char('0')).toUpper();

            // If we couldn't set the breakpoint, just do a normal step
            qDebug() << "Step Out: Failed to set breakpoint, falling back to step-in";
            stepIn();
        }
    }

    requestStepUpdate();  // continueExecution / stepIn refreshed a machine already stopped
}

void DebuggerWindow::frameStep()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::frameStep()";

    _breakpointTriggered = false;

    // Stop speed control auto-run when user manually frame-steps
    if (m_speedControl)
        m_speedControl->stop();

    if (_emulator)
    {
        // Execute one complete video frame
        bool skipBreakpoints = true;
        _emulator->RunFrame(skipBreakpoints);

        updateState();
    }
}

void DebuggerWindow::waitInterrupt()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::waitInterrupt()";

    if (!_emulator)
    {
        qWarning() << "No emulator instance";
        return;
    }

    // Clear any existing interrupt breakpoints
    clearInterruptBreakpoints();

    EmulatorContext* context = _emulator->GetContext();
    Z80* cpu = context && context->pCore ? context->pCore->GetZ80() : nullptr;
    if (!cpu)
    {
        qWarning() << "No CPU instance";
        return;
    }

    DebugManager* debugManager = _emulator->GetDebugManager();
    BreakpointManager* bpManager = debugManager->GetBreakpointsManager();
    Memory* memory = _emulator->GetMemory();

    // Check current interrupt mode
    uint8_t im = cpu->im;

    if (im == 1 || im == 0)  // IM1 or IM0 (both use 0x0038 handler)
    {
        // For IM1/IM0, set breakpoint at 0x0038
        uint16_t breakpointId = bpManager->AddExecutionBreakpoint(0x0038);
        bpManager->SetBreakpointGroup(breakpointId, IM1_BREAKPOINT_GROUP);
        qDebug() << "Set IM1/IM0 interrupt breakpoint at 0x0038";
    }
    else if (im == 2)  // IM2
    {
        // For IM2, the interrupt handler address is read from the vector table at (I << 8) | (data_bus)
        // The data bus can have any value (0-255), so we need to handle all possible vectors
        uint8_t i_reg = cpu->i;
        uint16_t interruptVectorTableBase = (uint16_t)(i_reg) << 8;
        uint8_t lsb = memory->DirectReadFromZ80Memory(interruptVectorTableBase);
        uint8_t msb = memory->DirectReadFromZ80Memory(interruptVectorTableBase + 1);
        uint16_t interruptHandler = (msb << 8) | lsb;

        uint16_t breakpointId = bpManager->AddExecutionBreakpoint(interruptHandler);
        bpManager->SetBreakpointGroup(breakpointId, IM2_BREAKPOINT_GROUP);
        qDebug() << "Set IM2 interrupt handler breakpoint at"
                 << QString("0x%1").arg(interruptHandler, 4, 16, QLatin1Char('0')).toUpper();
    }

    _waitingForInterrupt = true;
    updateState();

    // Continue execution automatically if paused
    if (_emulator && _emulator->IsPaused())
    {
        continueExecution();
    }
}

void DebuggerWindow::portOut()
{
    if (RemoteControlGuard::Refuse(this))  // an automation session holds the machine
        return;
    if (!_emulator) return;

    bool ok;
    const QString text = QInputDialog::getText(this, "Port OUT", "Port and value (e.g. #13AF #20, 0x7FFD 16):",
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok || text.trimmed().isEmpty()) return;

    const QStringList parts = text.split(QRegularExpression("[\\s,]+"), Qt::SkipEmptyParts);
    uint16_t port = 0;
    uint8_t value = 0;
    std::string error = "enter a port and a value";
    if (parts.size() != 2 ||
        !PortWrite::Parse(parts[0].toStdString(), parts[1].toStdString(), port, value, error))
    {
        QMessageBox::warning(this, "Port OUT", QString::fromStdString(error));
        return;
    }
    const PortWrite::Result result = PortWrite::Write(_emulator.get(), port, value, "qt");
    if (!result.ok)
    {
        QMessageBox::warning(this, "Port OUT", QString::fromStdString(result.error));
        return;
    }
    updateState();
}

void DebuggerWindow::showDeviceMemory()
{
    if (!_emulator) return;

    DeviceMemoryDialog dialog(_emulator, this);
    dialog.exec();
    updateState();
}

void DebuggerWindow::showDiskSector()
{
    if (!_emulator) return;

    DiskSectorDialog dialog(_emulator, this);
    dialog.exec();
    updateState();
}

void DebuggerWindow::showDiskFiles()
{
    if (!_emulator) return;

    DiskFilesDialog dialog(_emulator, this);
    dialog.exec();
    updateState();
}

void DebuggerWindow::showLiveSource()
{
    if (!_emulator)
        return;
    if (!_liveSourceWindow)
    {
        _liveSourceWindow = new LiveSourceWindow(_emulator, this);
        connect(_liveSourceWindow, &QObject::destroyed, this, [this]() { _liveSourceWindow = nullptr; });
    }
    _liveSourceWindow->show();
    _liveSourceWindow->raise();
    _liveSourceWindow->activateWindow();
}

void DebuggerWindow::updateSidePane()
{
    EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;  // lifetime-ok: read once, not kept
    const bool next = context && context->config.mem_model == MM_NEXT;
    if (next != _nextMachine)
    {
        _nextMachine = next;
        for (ReportPane* pane : _nextPanes)
        {
            pane->clearMarks();  // another machine: nothing to compare with
            _sideTabs->setTabVisible(_sideTabs->indexOf(pane), next);
        }
    }
    // The card panes show the card CPU in front's card (CardPanes::Front): a tab switch between `gs` and `ms` retargets them
    const DebugCpuId front = currentCpu();
    *_cardFollow = front;
    const CardPanes::Target target = CardPanes::Front(context, front);
    std::vector<bool> cardShown;
    cardShown.reserve(_cardPanes.size());
    for (const CardPanes::Pane& pane : _cardPanes)
        cardShown.push_back(CardPanes::Shown(pane.card, context, front));
    if (cardShown != _cardShown || target != _cardTarget)
    {
        _cardShown = cardShown;
        _cardTarget = target;
        for (size_t i = 0; i < _cardPanes.size(); i++)
        {
            const CardPanes::Pane& pane = _cardPanes[i];
            if (pane.pane)
                pane.pane->clearMarks();  // another card: nothing to compare with
            if (pane.board)
                pane.board->clearMarks();
            if (pane.trace)
                pane.trace->reset();  // another card: its own trace
            if (pane.analysis)
                pane.analysis->reset();  // another card: its own counts and marks
            if (pane.cpuAnalysis)
                pane.cpuAnalysis->reset();
            _sideTabs->setTabVisible(_sideTabs->indexOf(pane.widget()), cardShown[i]);
        }
    }
    const bool neogs = target == CardPanes::Target::Slot && CardPanes::NeoGSFitted(context);
    const char* card = target == CardPanes::Target::MultiSound ? " / MultiSound GS"
                       : neogs                                 ? " / NeoGS"
                       : target == CardPanes::Target::Slot     ? " / GS"
                                                               : "";
    _sideGroup->setTitle(QString("PC history") + (next ? " / Next" : "") + card);
    // The Devices tab follows the machine: another instance, model or card lists the boards again (a stop alone
    // does not: listing builds every device report)
    QString deviceKey;
    if (_emulator && context)
        deviceKey = QString::fromStdString(_emulator->GetId()) + '/' + QString::number(context->config.mem_model) + '/' +
                    QString::number(static_cast<int>(target)) + (neogs ? "/neogs" : "") + '/' +
                    QString::number(std::count(_cardShown.begin(), _cardShown.end(), true));
    if (deviceKey != _deviceKey)
    {
        _deviceKey = deviceKey;
        listDeviceBoards(true);
    }
    // The PC history records while its tab is in front of a shown window (records cost every instruction); the live
    // refresh of a Next tab runs while one is in front, a paused machine is refreshed by its stop (updateState)
    const bool shown = isVisible();
    const bool history = shown && _sideTabs->currentWidget() == _pcHistoryPane;
    if (_pcHistoryPane->isRecording() != history)
        _pcHistoryPane->setRecording(history);
    if (shown && (qobject_cast<ReportPane*>(_sideTabs->currentWidget()) || qobject_cast<BoardPane*>(_sideTabs->currentWidget()) ||
                  qobject_cast<DeviceTabs*>(_sideTabs->currentWidget()) ||
                  qobject_cast<SectionTimerPane*>(_sideTabs->currentWidget()) ||
                  qobject_cast<GsLwPane*>(_sideTabs->currentWidget()) || qobject_cast<GsMonitorPane*>(_sideTabs->currentWidget()) ||
                  qobject_cast<GsSendPane*>(_sideTabs->currentWidget()) ||
                  qobject_cast<GsAnalysisPane*>(_sideTabs->currentWidget()) ||
                  qobject_cast<GsCpuAnalysisPane*>(_sideTabs->currentWidget())))
        _nextPanesTimer->start();
    else
        _nextPanesTimer->stop();
}

void DebuggerWindow::refreshNextPanes(bool live)
{
    if (!_emulator || !isVisible())
        return;
    ReportPane* pane = qobject_cast<ReportPane*>(_sideTabs->currentWidget());
    BoardPane* board = qobject_cast<BoardPane*>(_sideTabs->currentWidget());
    GsLwPane* inspector = qobject_cast<GsLwPane*>(_sideTabs->currentWidget());
    GsMonitorPane* monitor = qobject_cast<GsMonitorPane*>(_sideTabs->currentWidget());
    GsSendPane* sendPane = qobject_cast<GsSendPane*>(_sideTabs->currentWidget());
    GsAnalysisPane* analysisPane = qobject_cast<GsAnalysisPane*>(_sideTabs->currentWidget());
    GsCpuAnalysisPane* cpuPane = qobject_cast<GsCpuAnalysisPane*>(_sideTabs->currentWidget());
    DeviceTabs* devices = qobject_cast<DeviceTabs*>(_sideTabs->currentWidget());
    SectionTimerPane* sectionTimer = qobject_cast<SectionTimerPane*>(_sideTabs->currentWidget());
    if ((!pane && !board && !inspector && !monitor && !sendPane && !analysisPane && !cpuPane && !devices && !sectionTimer) ||
        !_sideTabs->isTabVisible(_sideTabs->currentIndex()))
        return;
    if (!live && _emulator->IsDirectStepping())
        return;  // the stepping's end refreshes (updateState)
    Emulator::ContextLease lease = _emulator->LeaseContext();
    if (!lease)
        return;
    if (pane)
        pane->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
    else if (board)
        board->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
    else if (monitor)
        monitor->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
    else if (sendPane)
        sendPane->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
    else if (analysisPane)
        analysisPane->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
    else if (cpuPane)
        cpuPane->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
    else if (devices)
        devices->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh (the board in front only)
    else if (sectionTimer)
        sectionTimer->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh (one page of passes at most)
    else
        inspector->refresh(_emulator->GetContext(), live);  // lifetime-ok: the lease holds it for this refresh
}

void DebuggerWindow::listDeviceBoards(bool anotherMachine)
{
    std::vector<DeviceTabs::Board> boards;
    if (_emulator)
        if (Emulator::ContextLease lease = _emulator->LeaseContext())
            boards = DeviceTabs::List(lease.get());
    _deviceTabs->setBoards(boards);
    if (anotherMachine)
        _deviceTabs->clearMarks();  // another machine: nothing to compare with
    _sideTabs->setTabVisible(_sideTabs->indexOf(_deviceTabs), !boards.empty());
}

void DebuggerWindow::runBoardAction(BoardPane* pane, const QString& board, const QString& action, const QString& arg)
{
    if (!_emulator)
        return;
    {
        Emulator::ContextLease lease = _emulator->LeaseContext();
        if (!lease)
            return;
        pane->runAction(_emulator->GetContext(), board, action, arg);  // lifetime-ok: the lease holds it for this request
    }
    refreshNextPanes(!_emulator->IsPaused());
}

void DebuggerWindow::connectSectionTimer()
{
    connect(_sectionTimer, &SectionTimerPane::actionRequested, this, [this](const QString& action) {
        if (!_emulator || RemoteControlGuard::Refuse(this))  // an automation session holds the machine
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            _sectionTimer->runAction(lease.get(), action);
        }
        refreshNextPanes(!_emulator->IsPaused());
    });
    // The core said the timer changed (start, stop, clear, markers, a break), or the passes want an older page: read
    // again when the tab is in front (a paused machine has no live refresh)
    connect(_sectionTimer, &SectionTimerPane::refreshRequested, this, [this]() {
        if (_sideTabs->currentWidget() == _sectionTimer)
            refreshNextPanes(_emulator && !_emulator->IsPaused());
    });
    connect(_sectionTimer, &SectionTimerPane::addressPicked, this, [this](uint16_t address) {
        selectCpu(DebugCpuId::Main);
        ui->disassemblerWidget->goToAddress(address);
    });
    // A pass: the machine at the moment it started when the time-travel recording holds it, else its code
    connect(_sectionTimer, &SectionTimerPane::passPicked, this, [this](uint64_t frame, uint32_t tinframe, uint16_t pc) {
        if (!_emulator)
            return;
        selectCpu(DebugCpuId::Main);
        QString said;
        bool reached = false;
        if (!RemoteControlGuard::Refuse(this))  // an automation session holds the machine: the code only
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            EmulatorContext* context = lease ? lease.get() : nullptr;
            if (!context || !ttd::HasTimeTravelSession(context))
                said = tr("No time-travel recording: the code at %1").arg(QString::asprintf("#%04X", pc));
            else
            {
                const ttd::TTDReply reply = ttd::TTDControl(context).Execute(
                    {"seek", {{"frame", std::to_string(frame)}, {"tinframe", std::to_string(tinframe)}}});
                const StateNode* hit = reply.body.find("reached");
                const StateNode* message = reply.body.find("message");
                if (!reply.Ok())
                    said = QString::fromStdString(reply.message);
                else if (hit && hit->kind == StateNode::Kind::Bool && !hit->b)
                    said = message && !message->s.empty() ? QString::fromStdString(message->s)
                                                          : tr("The recording does not reach that moment");
                else
                    reached = true;
            }
        }
        if (reached)
        {
            said = tr("At the pass: frame %1, T %2").arg(frame).arg(tinframe);
            updateState();
        }
        ui->disassemblerWidget->goToAddress(pc);
        _sectionTimer->showNote(said);
    });
    connect(_sectionTimer, &SectionTimerPane::codeNotesChanged, this,
            [this]() { ui->disassemblerWidget->setSectionNotes(_sectionTimer->codeNotes()); });
}

void DebuggerWindow::connectGsMonitor(GsMonitorPane* monitor)
{
    // Pause / Continue: the window's own actions (the toolbar's)
    connect(monitor, &GsMonitorPane::pauseRequested, this, &DebuggerWindow::pauseExecution);
    connect(monitor, &GsMonitorPane::continueRequested, this, &DebuggerWindow::continueExecution);
    connect(monitor, &GsMonitorPane::sendConsoleRequested, this, &DebuggerWindow::showGsSend);
    // Turn on: the card's command log to ring through the history verb every plane drives, then shown at once
    connect(monitor, &GsMonitorPane::turnOnRequested, this, [this, monitor]() {
        if (!_emulator)
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            QString error;
            if (!monitor->turnOn(lease.get(), &error))
                qWarning() << "GS monitor: the command log did not turn on:" << error;
        }
        refreshNextPanes(!_emulator->IsPaused());
    });
    // A log row's action (A5.4): the breakpoint or the seek under the lease, then every view read again (the
    // breakpoint marks and lists, the machine at the sought moment)
    connect(monitor, &GsMonitorPane::rowActionRequested, this, [this, monitor](int action, int row, quint32 byte) {
        if (!_emulator || RemoteControlGuard::Refuse(this))  // an automation session holds the machine
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            monitor->runRowAction(lease.get(), static_cast<GsMonitorPane::RowAction>(action), row, byte);
        }
        updateState();
        refreshNextPanes(!_emulator->IsPaused());
    });
}

void DebuggerWindow::connectGsSend(GsSendPane* pane)
{
    // Send: the host driver's verb (gs send) under the lease; it never waits, the live refresh follows the send
    connect(pane, &GsSendPane::sendRequested, this, [this, pane]() {
        if (!_emulator)
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            pane->send(lease.get());
        }
        refreshNextPanes(!_emulator->IsPaused());
    });
}

void DebuggerWindow::showGsSend()
{
    for (const CardPanes::Pane& pane : _cardPanes)
        if (pane.send)
        {
            const int index = _sideTabs->indexOf(pane.send);
            if (index >= 0 && _sideTabs->isTabVisible(index))
            {
                _sideTabs->setCurrentIndex(index);
                pane.send->picker()->setFocus();
            }
            return;
        }
}

void DebuggerWindow::connectGsAnalysis(GsAnalysisPane* pane)
{
    // Turn on: the histories the tab reads (the command log; Writers also the port trace) to ring through the history
    // verb every plane drives, then shown at once
    connect(pane, &GsAnalysisPane::turnOnRequested, this, [this, pane]() {
        if (!_emulator)
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            QString error;
            if (!pane->turnOn(lease.get(), &error))
                qWarning() << "GS analysis: a history did not turn on:" << error;
        }
        refreshNextPanes(!_emulator->IsPaused());
    });
}

void DebuggerWindow::connectGsCpuAnalysis(GsCpuAnalysisPane* pane)
{
    // Start / Stop / Clear, On / Off / Reset / Release, Start port trace, the decay: the verbs every plane drives,
    // then shown at once
    connect(pane, &GsCpuAnalysisPane::actionRequested, this, [this, pane](const QString& action) {
        if (!_emulator)
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            QString error;
            if (!pane->runAction(lease.get(), action, &error))
                qWarning() << "GS analysis:" << action << "refused:" << error;
        }
        refreshNextPanes(!_emulator->IsPaused());
    });
}

void DebuggerWindow::connectZxDmaTrace(ZxDmaTraceView* trace)
{
    // Expanded: filled at once, not at the next tick (a paused machine has none)
    connect(trace, &ZxDmaTraceView::expandedChanged, this, [this](bool) { refreshNextPanes(_emulator && !_emulator->IsPaused()); });
    // Start / Stop / Clear: the GS port trace through tracecontrol, as every plane drives it
    connect(trace, &ZxDmaTraceView::captureRequested, this, [this, trace](const QString& op) {
        if (!_emulator)
            return;
        {
            Emulator::ContextLease lease = _emulator->LeaseContext();
            if (!lease)
                return;
            trace->capture(_emulator.get(), op);
        }
        refreshNextPanes(!_emulator->IsPaused());
    });
    // A row's host PC: the main CPU's disassembly at the instruction that made the access
    connect(trace, &ZxDmaTraceView::hostPcPicked, this, [this](uint16_t pc) {
        selectCpu(DebugCpuId::Main);
        ui->disassemblerWidget->goToAddress(pc);
    });
    // A row's card address: the card CPU's memory view, when one of its windows maps that RAM page now
    connect(trace, &ZxDmaTraceView::cardAddressPicked, this, [this, trace](uint32_t address) {
        if (!_emulator)
            return;
        std::optional<uint16_t> at;
        {
            const Emulator::ContextLease lease = _emulator->LeaseContext();
            at = CardPanes::CardCpuAddress(lease.get(), address);
        }
        if (!at)
        {
            trace->setNote(tr("Card RAM #%1 (page #%2) is not in a window of the card CPU now: the memory view shows "
                              "the card CPU's windows")
                               .arg(QString::number(address, 16).toUpper().rightJustified(6, QLatin1Char('0')),
                                    QString::number(address >> 14, 16).toUpper().rightJustified(2, QLatin1Char('0'))));
            return;
        }
        trace->setNote(QString());
        if (selectCpu(DebugCpuId::GS))
            showMemoryAt(*at);
    });
}

void DebuggerWindow::showPortWatch()
{
    if (!_emulator) return;

    PortWatchDialog dialog(_emulator, this);
    dialog.exec();
}

void DebuggerWindow::showRtc()
{
    if (!_emulator) return;

    RtcDialog dialog(_emulator, this);
    dialog.exec();
    updateState();
}

void DebuggerWindow::showPortEvents()
{
    if (!_emulator) return;

    // Not modal: the program runs (and records) while the window stays open
    if (!_portEventsDialog)
    {
        _portEventsDialog = new PortEventsDialog(_emulator, this);
        _portEventsDialog->setAttribute(Qt::WA_DeleteOnClose);
        // A hit sought: the panes show the machine there, the disassembly the instruction that made the access
        connect(_portEventsDialog, &PortEventsDialog::seekedTo, this, [this](uint16_t pc) {
            updateState();
            ui->disassemblerWidget->goToAddress(pc);
        });
    }
    _portEventsDialog->show();
    _portEventsDialog->raise();
    _portEventsDialog->activateWindow();
}

void DebuggerWindow::runTStates()
{
    clearStopBanner();  // the machine moves on
    if (!_emulator) return;

    bool ok;
    int tstates = QInputDialog::getInt(this, "Run T-States", "Number of T-states to execute:", 100, 1, 10000000, 1, &ok);
    if (!ok) return;

    _breakpointTriggered = false;
    _emulator->RunTStates(static_cast<unsigned>(tstates));
    updateState();
}

void DebuggerWindow::runToScanline()
{
    clearStopBanner();  // the machine moves on
    if (!_emulator) return;

    bool ok;
    int scanline = QInputDialog::getInt(this, "Run to Scanline", "Target scanline number:", 0, 0, 319, 1, &ok);
    if (!ok) return;

    _breakpointTriggered = false;
    _emulator->RunUntilScanline(static_cast<unsigned>(scanline));
    updateState();
}

void DebuggerWindow::runNScanlines()
{
    clearStopBanner();  // the machine moves on
    if (!_emulator) return;

    bool ok;
    int count = QInputDialog::getInt(this, "Run N Scanlines", "Number of scanlines to run:", 1, 1, 1000, 1, &ok);
    if (!ok) return;

    _breakpointTriggered = false;
    _emulator->RunNScanlines(static_cast<unsigned>(count));
    updateState();
}

void DebuggerWindow::runToPixel()
{
    clearStopBanner();  // the machine moves on
    if (!_emulator) return;

    _breakpointTriggered = false;
    _emulator->RunUntilNextScreenPixel();
    updateState();
}

void DebuggerWindow::runToInterrupt()
{
    clearStopBanner();  // the machine moves on
    if (!_emulator) return;

    _breakpointTriggered = false;
    _emulator->RunUntilInterrupt();
    updateState();
}

void DebuggerWindow::resetEmulator()
{
    clearStopBanner();  // the machine moves on
    qDebug() << "DebuggerWindow::resetEmulator()";

    if (_emulator)
    {
        _emulator->ResetFromHost();
    }

    // Update debugger state after the reset
    updateState();
}

void DebuggerWindow::showBreakpointManager()
{
    qDebug() << "DebuggerWindow::showBreakpointManager()";

    if (!_emulator)
    {
        QMessageBox::warning(this, "Warning", "No emulator selected");
        return;
    }

    BreakpointDialog dialog(_emulator, this);
    dialog.exec();

    // Update debugger state after dialog closes
    updateState();
}

std::vector<std::pair<QWidget*, std::string>> DebuggerWindow::contextPanes() const
{
    return {{ui->disassemblerWidget, "debug.disasm"},
            {ui->registersWidget, "debug.registers"},
            {ui->hexView, "debug.memory"},
            {ui->stackWidget, "debug.stack"}};
}

void DebuggerWindow::toggleBreakpointAtCursor()
{
    // The widget refuses while an automation session holds the machine (RemoteControlGuard) and repaints its marks
    ui->disassemblerWidget->toggleBreakpointAtCursor();
}

void DebuggerWindow::openBreakpoints()
{
    showBreakpointManager();
}

void DebuggerWindow::focusRegistersPane()
{
    _paneFocus->Focus(1);
}

void DebuggerWindow::focusMemoryPane()
{
    _paneFocus->Focus(2);
}

DisassemblerWidget* DebuggerWindow::disassembler() const
{
    return ui->disassemblerWidget;
}

QHexView* DebuggerWindow::memoryView() const
{
    return ui->hexView;
}

const std::vector<QString>& DebuggerWindow::paneNames()
{
    // The order of the focus ring (_paneFocus)
    static const std::vector<QString> names = {QStringLiteral("disassembly"), QStringLiteral("registers"),
                                               QStringLiteral("memory"), QStringLiteral("stack")};
    return names;
}

QString DebuggerWindow::focusedPane() const
{
    const int focused = _paneFocus->Focused();
    const int index = focused >= 0 ? focused : _paneFocus->Last();
    return index >= 0 && static_cast<size_t>(index) < paneNames().size() ? paneNames()[static_cast<size_t>(index)]
                                                                          : QString();
}

bool DebuggerWindow::focusPane(const QString& name)
{
    const auto it = std::find(paneNames().begin(), paneNames().end(), name);
    if (it == paneNames().end())
        return false;
    _paneFocus->Focus(static_cast<int>(it - paneNames().begin()));
    return true;
}

void DebuggerWindow::movePaneFocus(int delta)
{
    _paneFocus->Move(delta);
}

void DebuggerWindow::sendPaneKey(int key)
{
    _paneFocus->Key(key);
}

bool DebuggerWindow::showMemoryAt(uint16_t address)
{
    if (!_emulator || !_emulator->GetMemory())
        return false;
    if (IsCardCpu(currentCpu()) && !debuggercpu::Card(_emulator->LeaseContext().get(), currentCpu()))
        return false;
    changeMemoryViewZ80Address(address);
    return true;
}

std::optional<uint16_t> DebuggerWindow::memoryCursor() const
{
    const std::optional<uint16_t> base = memoryViewBase();
    if (!base || !ui->hexView->getDocument())
        return std::nullopt;
    return static_cast<uint16_t>(*base + (ui->hexView->offset() & 0x3FFF));
}

bool DebuggerWindow::setMemoryFollow(const QString& name)
{
    static const QStringList names = {"pc", "sp", "bc", "de", "hl", "ix", "iy", "off"};
    if (!names.contains(name))
        return false;
    _memoryFollow = name;
    showMemoryAtPc();
    emit memoryViewChanged();
    return true;
}

void DebuggerWindow::changeMemoryViewZ80Address(uint16_t addr)
{
    qDebug("DebuggerWindow::changeMemoryViewZ80Address");

    Memory* memory = _emulator ? _emulator->GetMemory() : nullptr;
    if (!memory)
        return;
    // A card's tab: the card CPU's 16 KB window holding the address, read by peeks (no side effects)
    if (const DebugCpuId cpu = currentCpu(); IsCardCpu(cpu))
    {
        const auto base = static_cast<uint16_t>(addr & 0xC000);
        std::vector<uint8_t> bytes;
        if (!CpuView::Read(_emulator->LeaseContext().get(), cpu, base, 0x4000, bytes) || bytes.size() != 0x4000)
            return;
        _cardMemoryBase = base;
        changeMemoryViewAddress(bytes.data(), bytes.size(), base, static_cast<uint16_t>(addr & 0x3FFF));
        return;
    }
    uint8_t bank = memory->GetZ80BankFromAddress(addr);
    uint8_t* pageAddress = memory->GetPhysicalAddressForZ80Page(bank);
    if (!pageAddress)
        return;
    _curPageOffset = memory->GetPhysicalOffsetForZ80Bank(bank);
    uint16_t addressInBank = addr & 0b0011'1111'1111'1111;
    size_t size = 0x4000;
    uint16_t offset = bank * 0x4000;

    changeMemoryViewAddress(pageAddress, size, offset, addressInBank);
}

/// Event to change Memory View to one of 4 Z80 memory pages
/// \param page
void DebuggerWindow::changeMemoryViewBank(uint8_t bank)
{
    qDebug("DebuggerWindow::changeMemoryViewBank");

    // Only 4 pages are available (4 x 16Kb pages in Z80 address space)
    bank &= 0b0000'0011;
    if (!_emulator)
        return;
    // A card's tab: the card CPU's window
    if (IsCardCpu(currentCpu()))
    {
        changeMemoryViewZ80Address(static_cast<uint16_t>(bank * 0x4000));
        return;
    }

    // Getting address of specified memory page
    Memory* memory = _emulator->GetMemory();
    _curPageOffset = memory->GetPhysicalOffsetForZ80Bank(bank);
    uint8_t* pageAddress = memory->MapZ80AddressToPhysicalAddress(bank * 0x4000);
    size_t size = 0x4000;
    uint16_t offset = bank * 0x4000;

    changeMemoryViewAddress(pageAddress, size, offset);
}

/// Event to change Memory View
/// \param address Physical address - start of memory view
/// \param size Size of memory view in bytes
/// \param offset Base offset for memory view display
void DebuggerWindow::changeMemoryViewAddress(uint8_t* address, size_t size, uint16_t offset, uint16_t currentAddress)
{
    if (!address || !size)
    {
        qDebug("DebuggerWindow::changeMemoryViewAddress - invalid parameters");
        throw std::logic_error("DebuggerWindow::changeMemoryViewAddress - invalid parameters");
    }

    qDebug(
        "DebuggerWindow::changeMemoryViewAddress - address: %p, size: 0x%04X, offset: 0x%02X, currentAddress: 0x%02X",
        address, (uint16_t)size, offset, currentAddress);
    ;

    // A stop shows the page again (a step may change memory): the rows whose bytes, highlights or cursor changed are
    // painted again, not the whole view (QHexView::beginChanges)
    ui->hexView->beginChanges();
    QByteArray data((const char*)address, size);
    QHexDocument* document = QHexDocument::fromMemory<QMemoryBuffer>(data);
    QHexDocument* previous = ui->hexView->getDocument();
    ui->hexView->setBaseAddress(offset);  // Set base offset for the whole hex view
    ui->hexView->setDocument(document);
    if (previous && previous->parent() == ui->hexView)
        previous->deleteLater();  // the view took it (one per stop): not kept until the window closes

    // Note: change offset position only after assigning document to HexView
    // otherwise widget is unaware of the document and where to jump so just skipping the request
    ui->hexView->gotoOffset(currentAddress);  // Position cursor on the byte with offset
    paintMemoryMetadata();
    ui->hexView->endChanges();
    emit memoryViewChanged();
}

void DebuggerWindow::showLabelManager()
{
    qDebug() << "DebuggerWindow::showLabelManager()";

    if (!_emulator)
    {
        QMessageBox::warning(this, "Warning", "No emulator selected");
        return;
    }

    // The labels of the processor in front (a card's tab: the card's own store)
    LabelManager* labels = _emulator->GetDebugManager()->GetLabelManager(currentCpu());
    if (!labels)
    {
        QMessageBox::warning(this, "Warning", "The processor in front has no labels");
        return;
    }
    LabelEditor labelEditor(labels, this);
    labelEditor.exec();

    // Update debugger state after dialog closes (if needed)
    updateState();  // Refresh in case labels changed that affect disassembly, etc.
}

void DebuggerWindow::showVisualizationWindow()
{
    qDebug() << "DebuggerWindow::showVisualizationWindow()";

    if (!_emulator)
    {
        QMessageBox::warning(this, "Warning", "No emulator selected");
        return;
    }

    // Create visualization window if it doesn't exist yet
    if (!_visualizationWindow)
    {
        _visualizationWindow = new DebugVisualizationWindow(_emulator);
        // Set window flags to stay on top of the debugger window
        _visualizationWindow->setWindowFlags(_visualizationWindow->windowFlags() | Qt::Window);

        // Connect window closed signal to reset our pointer
        connect(_visualizationWindow, &QObject::destroyed, [this]() { _visualizationWindow = nullptr; });
    }

    // Show and activate the window
    _visualizationWindow->show();
    _visualizationWindow->activateWindow();
    _visualizationWindow->raise();
}

/// endregion </Event handlers / Slots>

/// region <The processor tabs>

DebugCpuId DebuggerWindow::currentCpu() const
{
    return _cpuTabs ? _cpuTabs->current() : DebugCpuId::Main;
}

std::vector<DebugCpuId> DebuggerWindow::cpus() const
{
    return _cpuTabs ? _cpuTabs->cpus() : std::vector<DebugCpuId>{DebugCpuId::Main};
}

bool DebuggerWindow::selectCpu(DebugCpuId cpu)
{
    if (!_cpuTabs)
        return false;
    _cpuTabs->update();
    return _cpuTabs->select(cpu);
}

uint8_t DebuggerWindow::readCpuByte(uint16_t address)
{
    const Emulator::ContextLease lease = _emulator ? _emulator->LeaseContext() : Emulator::ContextLease{};
    return debuggercpu::Peek(lease.get(), currentCpu(), address);
}

Z80State* DebuggerWindow::cpuState()
{
    if (!_emulator)
        return nullptr;
    const DebugCpuId cpu = currentCpu();
    if (!IsCardCpu(cpu))
        return _emulator->GetZ80State();
    // A copy of the card's registers read now (its CPU state is the card's own, not a Z80State)
    Z80Registers registers{};
    if (!debuggercpu::Registers(_emulator->LeaseContext().get(), cpu, registers))
        return nullptr;
    static_cast<Z80Registers&>(_cardState) = registers;
    return &_cardState;
}

void DebuggerWindow::retargetPanes()
{
    const DebugCpuId cpu = currentCpu();
    ui->registersWidget->setCpu(cpu);
    ui->stackWidget->setCpu(cpu);
    ui->memorypagesWidget->setCpu(cpu);
    // The panes' titles name a card's CPU (a machine being removed is not read, as updateState)
    QString suffix;
    {
        const Emulator::ContextLease lease = _emulator ? _emulator->LeaseContext() : Emulator::ContextLease{};
        if (_emulator && !lease)
            return;
        if (IsCardCpu(cpu))
            suffix = QStringLiteral(" - ") + debuggercpu::Title(lease.get(), cpu);
    }
    ui->disassemblerWidget->setCpu(cpu);
    ui->registersGroup->setTitle(_registersTitle + suffix);
    ui->stackGroup->setTitle(_stackTitle + suffix);
    ui->pagesGroup->setTitle(_pagesTitle + suffix);
    ui->memoryGroup->setTitle(_memoryTitle + suffix);
    ui->disasmGroup->setTitle(_disasmTitle + suffix);
    // The view of the other CPU's memory goes; the CPU's own comes at its PC
    _cardMemoryBase.reset();
    ui->hexView->reset();
    if (_timeTravel)
        _timeTravel->refresh();
    if (!_emulator)
        return;
    ui->registersWidget->setZ80State(cpuState());
    if (_emulator->IsPaused() && !_emulator->IsDirectStepping())
    {
        ui->registersWidget->refresh();
        ui->stackWidget->refresh();
        ui->memorypagesWidget->refresh();
        showMemoryAtPc();
    }
    else
        ui->registersWidget->reset();
}

bool DebuggerWindow::cardStep(const char* kind, uint16_t address, QString* error)
{
    if (error)
        error->clear();
    const DebugCpuId cpu = currentCpu();
    if (!_emulator || !IsCardCpu(cpu))
        return false;
    if (RemoteControlGuard::Refuse(this))  // an automation session holds the machine
        return true;
    clearStopBanner();
    if (m_speedControl)
        m_speedControl->stop();
    // In the recorded past Step In / Over / Out and Run to Cursor replay the card's step through the history (rule
    // 3); live, or at the history's end (D-3: on live, unrecorded), the card's own step runs
    const std::string step = kind;
    if ((step == "in" || step == "over" || step == "out" || step == "to") && _timeTravel &&
        _timeTravel->stepForward(step, address))
        return true;
    // The machine runs until the card ends the step (or a breakpoint, or the deadline), then pauses: as eCat's card
    // tab steps, on this thread
    const execution::RunReply reply = execution::RunControl(_emulator).CardStep(
        execution::Requester{execution::Origin::Gui, {}}, cpu, kind, 1, address);
    if (!reply.Ok())
    {
        const QString said = QString::fromStdString(reply.message.empty() ? reply.error : reply.message);
        if (error)
            *error = said;
        qWarning() << "DebuggerWindow: card step refused:" << said;
    }
    updateState();
    emit screenRefreshRequested();
    return true;
}

/// endregion </The processor tabs>

void DebuggerWindow::prepareForShutdown()
{
    qDebug() << "DebuggerWindow::prepareForShutdown() - Propagating to all child widgets";

    // Set our own flag first
    _isClosing = true;

    // Propagate to all child widgets that have refresh methods
    if (ui)
    {
        if (ui->disassemblerWidget)
        {
            ui->disassemblerWidget->prepareForShutdown();
        }
        if (ui->registersWidget)
        {
            ui->registersWidget->prepareForShutdown();
        }
        if (ui->memorypagesWidget)
        {
            ui->memorypagesWidget->prepareForShutdown();
        }
        if (ui->stackWidget)
        {
            ui->stackWidget->prepareForShutdown();
        }
        // hexView is a 3rd party widget without our shutdown pattern
    }

    // Propagate to visualization window (separate window, not in UI)
    if (_visualizationWindow)
    {
        _visualizationWindow->prepareForShutdown();
        _visualizationWindow->close();
        delete _visualizationWindow;
        _visualizationWindow = nullptr;
    }

    qDebug() << "DebuggerWindow::prepareForShutdown() - All child widgets notified";
}

#include "moc_debuggerwindow.cpp"
