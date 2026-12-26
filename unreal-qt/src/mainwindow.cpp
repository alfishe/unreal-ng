#include "mainwindow.h"
#ifdef ENABLE_CONTROLLERS
#include "profiles/videoprofile.h"
#endif
#include <emulator/video/displaygeometry.h>
#include "loaders/snapshot/snapshotlauncher.h"
#include "loaders/snapshot/snapshotpipeline.h"
#include "emulator/slots/slotcontrol.h"
#include "emulator/savesnapshotchoices.h"
#include "emulator/statetransferchoices.h"
#include <algorithm>

#include "emulator/media/mediacontrol.h"
#include "emulator/media/mediaformatregistry.h"
#include "media/droppaths.h"
#include "media/floppymove.h"
#include "media/droptargetoverlay.h"
#include "media/flattendialog.h"
#include "media/core/closeprompt.h"
#include "emulator/media/modelswitch.h"
#include "emulator/machinevariants.h"

#include <QDesktopServices>
#include <QJsonObject>
#include <QProcess>
#include <QUrl>
#include <QCursor>
#include <QWindow>
#include <QClipboard>
#include <QGuiApplication>

#include "emulator/mainloop.h"
#include "emulator/video/screenshotter.h"

#include "base/featuremanager.h"
#include "emulator/media/recentfiles.h"
#include "widgets/ttdwidget.h"
#include "widgets/picturefit.h"
#include "widgets/windowviewprovider.h"
#ifdef ENABLE_RECORDING
#include "widgets/windowrecorder.h"
#include "widgets/recordingwidget.h"
#endif

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include <stdio.h>
#include <webapi/src/automation-webapi.h>

#include <QCloseEvent>
#include <QCoreApplication>
#include <QPointer>
#include <QDebug>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QStandardPaths>
#include <QDir>
#include <QDateTime>
#include <QMessageBox>
#include <QMimeData>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QThread>
#include <QJsonArray>
#include <QTimer>
#include <QVBoxLayout>

#include "3rdparty/message-center/eventqueue.h"
#include "common/dockingmanager.h"
#include "controllers/controllersdialog.h"
#ifdef __linux__
#include "platform/linux/steamdeckgamemode.h"
#endif
#include "controllers/controllersmenu.h"
#include "controllers/controllertoast.h"
#include "controllers/guiactions.h"
#include "emulator/actions/actionregistry.h"
#include "controllers/hostcontrollers.h"
#include "platform/windowlesssession.h"
#include "controllers/surfacestatusicon.h"
#include "controllers/streamdeckpage.h"
#include "controllers/surfacetargets.h"
#include "common/modulelogger.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/disassemblerwidget.h"
#include "debugger/symbolbundlepreferences.h"
#include "emulator/filemanager.h"
#include "emulator/hostkeyboardmenu.h"
#include "emulator/keyboardmanager.h"
#include "emulator/soundcharacterpreferences.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/notifications.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/soundmanager.h"
#include "debugger/widgets/audiosettingswidget.h"
#include "cardslots/midiactivitywindow.h"
#include "ui/videosyncwindow.h"
#include "cardslots/slotchangecontroller.h"
#include "cardslots/slotswindow.h"
#include "nextlayers/nextlayerswindow.h"
#include "osdkeyboard/osdkeyboardwindow.h"
#include "ui/temporaleffectsdialog.h"
#include "hud/qt/hudoverlaywrapper.h"
#include "hud/qt/hudsettingsdialog.h"
#include "hud/core/hudmodel.h"
#ifdef ENABLE_RECORDING
#include "debugger/widgets/videorecordingwidget.h"
#include "emulator/capture/recordingcontrol.h"
#endif
#include "base/featuremanager.h"
#include "emulator/video/screen.h"  // For DisplayViewport, ViewportPresets
// Avoid Qt 'signals' macro conflict with WD1793State::signals member
#undef signals
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793.h"

#define signals Q_SIGNALS
#include "loaders/disk/loader_fdi.h"
#include "loaders/rzx/rzxreader.h"
#include "loaders/nex/loadernex.h"
#include "loaders/snapshot/loaderspg.h"
#include "loaders/snapshot/szx/loaderszx.h"
#include "tape/tapeimportaudiodialog.h"  // tape-audio-bridge §7.3
#include "common/filehelper.h"
#include "common/stringhelper.h"
#include "ui_mainwindow.h"
#include "debugger/externaldebuggers.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcontrol.h"
#include "emulator/mousecapturecontroller.h"
#include "emulator/companioncontroller.h"
#include "emulator/remotecontrolguard.h"
#include "automation/common/guimethods.h"
#include "guicontrol/corebridge.h"
#include "guicontrol/host.h"
#include "guicontrol/screenbinding.h"
#include "guicontrol/windowbinding.h"
#include "guiplane/debuggercontrol.h"
#include "guiplane/handheldcontrol.h"
#include "handheld/handheldmenu.h"
#include "handheld/handheldmode.h"
#include "handheld/handheldpad.h"
#include "guiplane/programcontrol.h"

namespace
{
/// Where a quick drop goes when the plan has no default and nobody can be asked: a folder goes to a
/// card, hard disk or CD (a TS-Conf game folder is an SD card, not a TR-DOS disk) when the machine
/// has one; anything else to the first target of the plan's order (the boot slot first)
int QuickDropTarget(const MediaPlan& plan)
{
    if (plan.file.folder)
    {
        for (size_t i = 0; i < plan.targets.size(); i++)
        {
            if (plan.targets[i].as != FileKind::Floppy && plan.targets[i].as != FileKind::Tape)
                return static_cast<int>(i);
        }
    }
    return 0;
}

// B9: the core refuses actions that would destroy a TTD recording; tell the user why instead of failing silently
// (asked of the machine state coordinator, which logs the refusal as the Qt UI's)
bool RefusedWhileRecording(QWidget* parent, Emulator& emulator, Emulator::MediaChange change, uint8_t drive,
                           const std::string& what)
{
    const std::string refusal = emulator.AskMediaChange(change, drive, what);
    if (refusal.empty())
        return false;
    QMessageBox::warning(parent, QObject::tr("TTD Recording Active"), QString::fromStdString(refusal));
    return true;
}

// Convert std::vector<std::string> to QStringList
QStringList toQStringList(const std::vector<std::string>& v)
{
    QStringList result;
    for (const auto& s : v)
        result << QString::fromStdString(s);
    return result;
}

// Build filter pattern with both cases: "*.ext *.EXT"
QString buildExtPattern(const QStringList& exts)
{
    QStringList patterns;
    for (const QString& ext : exts)
    {
        patterns << QString("*.%1").arg(ext.toLower());
        patterns << QString("*.%1").arg(ext.toUpper());
    }
    return patterns.join(" ");
}

// Build a complete filter group: "Label (*.ext *.EXT ...)"
QString buildFilterGroup(const QString& label, const QStringList& exts)
{
    return QString("%1 (%2)").arg(label, buildExtPattern(exts));
}

// The screen's frames by time for the screen widget, and the video presentation latency readout (EMA 1/8, half of
// the realtime A/V offset): when the frame reaches the screen minus its latch. The frames in order for smooth motion
// ([VIDEO] SmoothMotion)
/// View > Video Synchronization into an instance's [VIDEO] settings: on = smooth motion auto (VRR, else a fitting
/// display rate, else interpolation), present policy auto, display rate match; off = the frame of each refresh
/// (smooth motion off, present policy vsync, display rate keep)
void ApplyVideoSync(CONFIG& config, bool on)
{
    config.smoothMotion = static_cast<uint8_t>(on ? smoothmotion::Mode::Auto : smoothmotion::Mode::Off);
    config.presentPolicy = static_cast<uint8_t>(on ? PresentPolicy::Auto : PresentPolicy::Vsync);
    config.displayRate = static_cast<uint8_t>(on ? DisplayRate::Match : DisplayRate::Keep);
}

ScreenFrames TimedFrameSource(Screen* screen, EmulatorContext* context)
{
    ScreenFrames source;
    source.next = [screen, context](uint64_t afterSerial, uint8_t* dst, size_t dstSize, PresentFrameInfo* info) {
        return context && screen->CopyNextFrame(afterSerial, dst, dstSize, info, false);
    };
    if (context && context->config.smoothMotion <= static_cast<uint8_t>(smoothmotion::Mode::InterpolateLite))
        source.smooth = static_cast<smoothmotion::Mode>(context->config.smoothMotion);
    source.onCpu = context && context->config.effectsOnCpu;
    if (context && context->config.presentPolicy <= static_cast<uint8_t>(PresentPolicy::Vsync))
        source.policy = static_cast<PresentPolicy>(context->config.presentPolicy);
    if (context && context->config.displayRate <= static_cast<uint8_t>(DisplayRate::Match))
        source.displayRate = static_cast<DisplayRate>(context->config.displayRate);
    source.at = [screen, context](int64_t hostNs, uint8_t* dst, size_t dstSize, PresentFrameInfo* info) {
        PresentFrameInfo shown;
        if (info)
            shown.content = info->content;  // the version the caller's buffer holds: not copied again
        if (!context || !screen->CopyFrameAt(hostNs, dst, dstSize, &shown))
            return false;
        if (info)
            *info = shown;
        // A refresh asks with `info`; a grab (a screenshot, no info) is not a frame reaching the screen
        if (info && shown.latchNs != 0)
        {
            // Signed EMA: unsigned (sample - prev) wraps when the new sample is smaller, exploding the average
            const int64_t sample = std::clamp<int64_t>((hostNs - shown.latchNs) / 1000, 0, 1000000);
            const int64_t prev = context->pVideoPresentLatencyUs.load(std::memory_order_relaxed);
            const int64_t next = (prev == 0) ? sample : prev + (sample - prev) / 8;
            context->pVideoPresentLatencyUs.store(static_cast<uint32_t>(std::clamp<int64_t>(next, 0, 1000000)),
                                                  std::memory_order_relaxed);
        }
        return true;
    };
    return source;
}
}  // namespace

// region <Constructors / destructors>

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent), ui(new Ui::MainWindow)
{
    // Load the last used directories from settings
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
    _lastDirectory = settings.value("LastFileDirectory", QCoreApplication::applicationDirPath()).toString();
    _lastSaveDirectory = settings.value("LastSaveDirectory", QCoreApplication::applicationDirPath()).toString();
    _autostartDisks = settings.value("AutostartDisks", true).toBool();
    // macOS Command key: "host" (default, never sent to the machine) | "gui" (the PC Win key)
    KeyboardManager::setCommandKeyToGuest(
        settings.value("Keyboard/MacCommandKey", "host").toString().compare("gui", Qt::CaseInsensitive) == 0);
    qDebug() << "Loading last directory from settings:" << _lastDirectory;

#ifdef ENABLE_AUTOMATION
    _automation = &Automation::GetInstance();
#endif  // ENABLE_AUTOMATION

    // Intercept all keyboard and mouse events
    // qApp->installEventFilter(this);

    // Instantiate all child widgets (UI form auto-generated)
    ui->setupUi(this);

    // Store original palette
    _originalPalette = palette();

    // Register fullscreen shortcut with application-wide context
    // (works even when menu bar is hidden in fullscreen mode).
    // Cmd+F on macOS, Alt+Enter elsewhere (KeyboardManager::fullScreenKey: Ctrl+F is the machine's Symbol Shift + F)
    auto* fullScreenShortcut = new QShortcut(QKeySequence(KeyboardManager::fullScreenKey()), this);
    _fullScreenShortcut = fullScreenShortcut;
    fullScreenShortcut->setContext(Qt::ApplicationShortcut);
    connect(fullScreenShortcut, &QShortcut::activated, this, &MainWindow::handleFullScreenShortcut);

    // Put emulator screen into resizable content frame
    // Wrapper auto-selects GPU or software backend
    QFrame* contentFrame = ui->contentFrame;
    restoreRendererSetting();
    _screenWrapper = new DeviceScreenWrapper(contentFrame);
    _screenWrapper->setIntegerScale(_integerScale);
    registerWindowView();
    // Windows that show the same moment as the screen refresh with it
    connect(_screenWrapper, &DeviceScreenWrapper::refreshed, this, [this]() {
        if (_ft812DebugWindow && _ft812DebugWindow->isVisible())
            _ft812DebugWindow->refresh();
    });

    // A new video mode (or crop) resizes the window to it at the same zoom, until the user sizes it by hand
    connect(_screenWrapper, &DeviceScreenWrapper::pictureGeometryChanged, this, [this]() {
        updateScreenMinimumSize();  // at once: even a window sized by hand must not drop below 1x of the new mode
        scheduleRefit();
    });

    // Forward drag/drop from GPU window to main window
    // The slot chooser, drop zones and refusal over the screen (media-drop-targets M4)
    _dropOverlay = new DropTargetOverlay(this);
    _dropHoldTimer.setSingleShot(true);
    _dropHoldTimer.setInterval(1500);
    connect(&_dropHoldTimer, &QTimer::timeout, this, [this]() {
        if (!_dragActive || _dragPath.isEmpty() || !_emulator)
            return;
        const MediaPlan plan = MediaTargets::Plan(_emulator->GetContext(), MediaTargets::Classify(_dragPath.toStdString()));
        if (plan.targets.size() < 2)
            return;
        _pendingPlacement = {_dragPath, false, LoadOrigin::Drop, true};
        // Held still, the drop goes where a quick drop would (drive A, with autostart), not to the tile that
        // happens to open under the cursor
        _dropOverlay->showZones(dropArea(), QFileInfo(_dragPath).fileName(), plan,
                                plan.defaultTarget >= 0 ? plan.defaultTarget : QuickDropTarget(plan));
    });
    connect(_dropOverlay, &DropTargetOverlay::targetChosen, this, [this](int index) {
        clearDropVerdict();
        if (!_pendingPlacement.active || index < 0 || index >= static_cast<int>(_dropOverlay->plan().targets.size()))
            return;
        const PendingPlacement request = _pendingPlacement;
        _pendingPlacement.active = false;
        const std::string slot = _dropOverlay->plan().targets[static_cast<size_t>(index)].slotId;
        const bool mountOnly = request.mountOnly || QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);
        QTimer::singleShot(0, this, [this, request, slot, mountOnly]() {
            placeMedium(request.path, MediaTargets::Classify(request.path.toStdString()), mountOnly, request.origin, slot);
        });
    });
    connect(_dropOverlay, &DropTargetOverlay::droppedOutside, this, [this]() {
        // Released away from the zones: the same slots, picked by a click
        clearDropVerdict();
        // Re-planned: the media manager's slots may have changed since the zones were shown
        const MediaPlan plan = _emulator ? MediaTargets::Plan(_emulator->GetContext(),
                                                              MediaTargets::Classify(_pendingPlacement.path.toStdString()))
                                         : _dropOverlay->plan();
        _dropOverlay->showChooser(dropArea(), QFileInfo(_pendingPlacement.path).fileName(), plan);
    });
    connect(_dropOverlay, &DropTargetOverlay::cancelled, this, [this]() {
        _pendingPlacement.active = false;
        clearDropVerdict();
    });

    connectScreenDrops();

    _hudWrapper = new HudOverlayWrapper(_screenWrapper->widget(), _screenWrapper->isGPUAccelerated());
    _hudWrapper->setVisible(false);
    _screenWrapper->setHudOverlay(_hudWrapper->softwareOverlay());
    
    // NOTE: We do NOT use a layout manager for contentFrame. 
    // DeviceScreen maintains its aspect ratio itself (fitToParent), which fights Qt layouts.
    // We fit and center it in resizeEvent, showEvent and on framebuffer geometry changes (init).
    /*
        QSizePolicy dp;
        dp.setHorizontalPolicy(QSizePolicy::Expanding);
        dp.setVerticalPolicy(QSizePolicy::Expanding);
        _screenWrapper->widget()->setSizePolicy(dp);
    */

    // Create bridge between GUI and emulator
    _emulatorManager = EmulatorManager::GetInstance();

    // Create central UI binding for emulator state
    m_binding = new EmulatorBinding(this);
    connect(m_binding, &EmulatorBinding::stateChanged, this, &MainWindow::onBindingStateChanged);
    // This window as a view of the core's TargetState (Stream Deck targeting.md): the instance it shows and the focus
    // order decide what a surface following the focus drives, and what a WebAPI call without an id acts on (T-1)
    _surfaceTargets = new SurfaceTargets(m_binding, tr("Main window"), this);

    // Init audio subsystem (initialize once, keep running)
    _soundManager = new AppSoundManager();

    // Device reroute (hotplug / OS default-output change) at a different
    // native rate: republish so the emulator's DRC resampler re-bases its
    // core->device ratio - no emulator or sound-stack restart needed
    connect(_soundManager, &AppSoundManager::deviceReinitialized, this, [this](uint32_t sampleRate) {
        if (_emulator)
            _emulator->SetAudioDeviceSampleRate(sampleRate);
    });

    {
        QMutexLocker locker(&_audioMutex);
        // A windowless session is heard by nobody (agents, tests): silent, the device still the clock
        _soundManager->setSilent(!WindowlessSessionUses("sound"));
        if (_soundManager->init())
        {
            _audioInitialized = true;
            // Audio device starts on-demand when first emulator is created (avoids idle hissing)
            qDebug() << "MainWindow - Audio device initialized and started (will run continuously)";
        }
        else
        {
            qWarning() << "MainWindow - Failed to initialize audio device";
        }
    }

    // Instantiate Logger window
    logWindow = new LogWindow();

    // Instantiate debugger window. Hidden at start: Debug -> Debugger -> Embedded shows it,
    // and debug instrumentation is enabled only while it is visible
    debuggerWindow = new DebuggerWindow();
    debuggerWindow->setBinding(m_binding);  // Connect to central binding
    debuggerWindow->reset();
    connect(debuggerWindow, &DebuggerWindow::visibilityChanged, this, &MainWindow::handleDebuggerVisibilityChanged);

    // Connect debugger screen refresh signal (for speed control stepping)
    // Handle it the same way as MessageCenter refresh (see line 1459)
    connect(debuggerWindow, &DebuggerWindow::screenRefreshRequested, this, [this]() {
        if (_screenWrapper)
        {
            _screenWrapper->refresh();
        }
    });

    _dockingManager = new DockingManager(this);
    // Glue the docked debugger to the main window at the OS level where
    // possible (macOS child window) so it follows without lagging behind
    // move events while dragging
    _dockingManager->addDockableWindow(debuggerWindow, Qt::LeftEdge, /*useNativeChildWindow=*/true);
    _dockingManager->addDockableWindow(logWindow, Qt::RightEdge);

    // Instantiate tape manager window (design §9.4): one instance per app
    // session, hidden by default — View → Tape Manager shows it
    tapeManagerWindow = new TapeManagerWindow();
    tapeManagerWindow->setBinding(m_binding);
    _dockingManager->addDockableWindow(tapeManagerWindow, Qt::BottomEdge);

    // Media panel (media-control-design.md §3.9): hidden by default, Tools → Media
    mediaPanelWindow = new MediaPanelWindow();
    mediaPanelWindow->setBinding(m_binding);
    _dockingManager->addDockableWindow(mediaPanelWindow, Qt::BottomEdge);

    // Host game controllers (controller-manager ui-ux.md §8): the service runs for the whole session; the dialog is
    // hidden until Tools → Controllers
    _hostControllers = new HostControllers(m_binding, this);
    _hostControllers->SetShortcutWindows(this, debuggerWindow);
    _hostControllers->SetDebuggerOpener([this] { handleDebuggerToggled(true); });
    _controllersDialog = new ControllersDialog(_hostControllers, this);
    // The floppy drive under the hand: the handheld (Steam Deck) only for now
    _hostControllers->SetDriveHapticsAllowed(handheld::IsHandheldMode());
    _controllersDialog->setSurfaceTargets(_surfaceTargets);
    connect(_hostControllers, &HostControllers::notice, this,
            [this](const QString& text) { statusBar()->showMessage(text, 5000); });
    // Host actions (debug-and-ttd.md §3, control surfaces architecture §3): a device's action bindings go to the core
    // ActionRegistry (the instance's actions worker) or, for a GUI control plane command, to the program's host.
    // A seek's marks come back to the device that moved: it feels them (control surfaces architecture.md §9)
    GuiActionHooks guiHooks{[this](const QString& text) { statusBar()->showMessage(text, 3000); },
                            [this](const std::string& device, const std::vector<std::string>& marks) {
                                _hostControllers->PlayMarks(device, marks);
                            }};
    _guiActions = std::make_unique<GuiActions>(m_binding, std::move(guiHooks));
    _controllersDialog->setActions(&_guiActions->Registry());
    connect(_hostControllers, &HostControllers::actionTriggered, this,
            [this](const HostActionEvent& event) { _guiActions->Trigger(event); });
    connect(_hostControllers, &HostControllers::gameVideoChanged, this, &MainWindow::applyGameVideo);
    // The debugger closed: a debug.* context the GUI set returns to the default
    connect(debuggerWindow, &DebuggerWindow::visibilityChanged, _hostControllers, &HostControllers::OnDebuggerVisible);
    _controllerToast = new ControllerToast(this);
    connect(_hostControllers, &HostControllers::autoDecided, this, [this](const QString& text) {
        _controllerToast->showText(text, QRect(mapToGlobal(QPoint(0, 0)), size()));
    });
    connect(_controllerToast, &ControllerToast::keepRequested, this, [this] {
#ifdef ENABLE_CONTROLLERS
        QString error;
        statusBar()->showMessage(_hostControllers->KeepAutoDecision(error) ? tr("Controller choice kept for this program")
                                                                          : error,
                                 5000);
#endif
    });
    connect(_controllerToast, &ControllerToast::changeRequested, this, [this] {
        _controllersDialog->show();
        _controllersDialog->raise();
        _controllersDialog->activateWindow();
    });
    // ui-ux.md §3.5: an unknown pad's first connection offers the learn wizard
    connect(_hostControllers, &HostControllers::unknownDeviceConnected, this,
            [this](const QString& name, const QString& device) {
                _controllerToast->showText(tr("%1 connected: the emulator does not know this pad").arg(name),
                                           QRect(mapToGlobal(QPoint(0, 0)), size()), ControllerToast::Kind::Learn,
                                           device);
            });
    connect(_controllerToast, &ControllerToast::learnRequested, this, [this](const QString& device) {
        _controllersDialog->show();
        _controllersDialog->raise();
        _controllersDialog->activateWindow();
        const QString why = _controllersDialog->openLearnWizard(device.toStdString());
        if (!why.isEmpty())
            statusBar()->showMessage(why, 5000);
    });
    // ui-ux.md §8: a pad's first connection on this computer, and a pad gone while the machine runs
    connect(_hostControllers, &HostControllers::deviceConnected, this,
            [this](const QString& name, const QString& connector, bool first) {
                if (!first)
                    return;
                _controllerToast->showText(connector.isEmpty() ? tr("%1 connected").arg(name)
                                                               : tr("%1 connected → %2").arg(name, connector),
                                           QRect(mapToGlobal(QPoint(0, 0)), size()), ControllerToast::Kind::Connected);
            });
    connect(_hostControllers, &HostControllers::deviceDisconnected, this, [this](const QString& name, bool paused) {
        _controllerToast->showText(paused ? tr("%1 disconnected: paused").arg(name) : tr("%1 disconnected").arg(name),
                                   QRect(mapToGlobal(QPoint(0, 0)), size()), ControllerToast::Kind::Disconnected);
    });

    // Network window (network TDD §8): hidden by default, Tools → Network
    networkWindow = new NetworkWindow();
    networkWindow->setBinding(m_binding);
    _dockingManager->addDockableWindow(networkWindow, Qt::RightEdge);
    trafficWindow = new TrafficWindow();
    trafficWindow->setBinding(m_binding);
    _dockingManager->addDockableWindow(trafficWindow, Qt::RightEdge);

    // Slot changes (ZX-bus slots, Q1 / Q6): every change restarts the machine; the window follows the new one
    SlotChangeController::Hooks slotHooks;
    slotHooks.beforeRelease = [this](Emulator&) { unbindFromEmulator(); };
    slotHooks.adopt = [this](std::shared_ptr<Emulator> emulator, const ModelSwitch::RunStateBefore& before) {
        adoptEmulator(emulator, EmulatorOrigin::CreatedByGui);
        ModelSwitch::StartAsBefore(*emulator, before, [&emulator]() { emulator->StartAsync(); });
    };
    slotHooks.restarting = [this](bool on) { _switchingModel = on; };
    _slotChangeController = new SlotChangeController(std::move(slotHooks), this);
    networkWindow->setController(_slotChangeController);   // the network cards are slots (Q11)

    // Slots window: hidden by default, Machine -> Slots
    _slotsWindow = new SlotsWindow();
    _slotsWindow->setBinding(m_binding);
    _slotsWindow->setController(_slotChangeController);
    _dockingManager->addDockableWindow(_slotsWindow, Qt::RightEdge);

    // Next layers: hidden by default, View -> Next Layers
    _nextLayersWindow = new NextLayersWindow();
    _nextLayersWindow->setBinding(m_binding);
    _dockingManager->addDockableWindow(_nextLayersWindow, Qt::RightEdge);

    // The on-screen keyboard: a tool window of its own, hidden until View -> On-screen Keyboard or unrealqt.osd_keyboard
    // Handheld mode: an overlay the screen draws over the game (gamescope shows one window of the app)
    const bool handheldMode = handheld::IsHandheldMode();
    _osdKeyboardWindow = new OsdKeyboardWindow(this, handheldMode);
    _osdKeyboardWindow->setBinding(m_binding);
    if (handheldMode)
    {
        installHandheldOverlay();
        connect(_osdKeyboardWindow, &OsdKeyboardWindow::overlayChanged, this, [this]() {
            if (_screenWrapper)
                _screenWrapper->updateOverlay();
        });
    }

    // The handheld menu (Steam Deck Game Mode): a child of the screen's frame, drawn over the paused picture
    if (handheldMode)
    {
        HandheldMenu::Hooks hooks;
        hooks.emulator = [this]() -> Emulator* { return m_binding ? m_binding->emulator() : nullptr; };
        hooks.context = [this]() -> EmulatorContext* { return m_binding ? m_binding->context() : nullptr; };
        hooks.grabPicture = [this]() {
            WindowViewGrab grab;
            std::string error;
            if (!_screenWrapper || !_screenWrapper->grabWindowView(grab, error, false) || grab.width == 0)
                return QImage();
            return QImage(grab.rgba.data(), grab.width, grab.height, QImage::Format_RGBA8888).copy();
        };
        hooks.showScreen = [this](bool on) {
            if (_screenWrapper && _screenWrapper->widget())
                _screenWrapper->widget()->setVisible(on);
        };
        hooks.quit = [this]() { close(); };
        hooks.keyboards = [this]() {
            std::vector<std::pair<std::string, QString>> list{{"", tr("The machine's own")},
                                                              {"minimal", tr("Minimal")},
                                                              {"steam", tr("Steam keyboard")}};
            if (_osdKeyboardWindow)
                for (auto& picture : _osdKeyboardWindow->fittingPictures())
                    list.push_back(std::move(picture));
            return list;
        };
#ifdef ENABLE_CONTROLLERS
        hooks.driveHaptics = [this]() { return _hostControllers && _hostControllers->DriveHaptics(); };
        hooks.setDriveHaptics = [this](bool on) {
            if (_hostControllers)
                _hostControllers->SetDriveHaptics(on);
        };
#endif
        hooks.keyboard = [this]() { return _osdKeyboardWindow ? _osdKeyboardWindow->forced() : std::string(); };
        hooks.setKeyboard = [this](const std::string& id) {
            std::string error;
            if (_osdKeyboardWindow && !_osdKeyboardWindow->setForced(id, error))
                statusBar()->showMessage(QString::fromStdString(error), 3000);
        };
        hooks.notice = [this](const QString& text) { statusBar()->showMessage(text, 3000); };
        hooks.showKeyboard = [this]() {
            _menuManager->setOsdKeyboardChecked(true);
            handleOsdKeyboardToggled(true);
        };
        // A card change from the menu: the SlotControl flow without the desktop's questions (no dialog in Game Mode).
        // The plan's removals are accepted (the menu said a change restarts the machine), unsaved media of a removed
        // card refuse the change; the window follows the restarted machine as with the Slots window
        hooks.changeSlot = [this](const std::string& verb, const std::string& slot, const std::string& card) -> QString {
            Emulator* emulator = m_binding ? m_binding->emulator() : nullptr;
            if (emulator == nullptr)
                return tr("No machine");
            SlotControlRequest request;
            request.verb = verb;
            request.emulatorId = emulator->GetId();
            request.slot = slot;
            request.card = card;
            request.replaceIfIncompatible = true;
            request.startWhenRunning = true;
            request.beforeRelease = [this](Emulator&) { unbindFromEmulator(); };
            _switchingModel = true;
            const SlotControlReply reply = SlotControl::Execute(request);
            _switchingModel = false;
            if (reply.emulator)
                adoptEmulator(reply.emulator, EmulatorOrigin::CreatedByGui);
            if (!reply.Ok())
                return reply.message.empty() ? QString::fromStdString(reply.status) : QString::fromStdString(reply.message);
            return {};
        };
        _handheldMenu = new HandheldMenu(std::move(hooks), ui->contentFrame);

        // The pads as the UI reads them: Menu and View always, everything while the menu or the keyboard is up;
        // nothing of it reaches the machine (no profile, layer or context of the router in between)
        _handheldPad = new HandheldPad(this);
        connect(_handheldPad, &HandheldPad::verb, this,
                [this](HandheldPad::Verb verb) { handleHandheldVerb(static_cast<int>(verb)); });
        connect(_handheldMenu, &HandheldMenu::stateChanged, this, &MainWindow::updateHandheldGrab);
#ifdef ENABLE_CONTROLLERS
        if (_hostControllers)
        {
            auto alive = std::make_shared<std::atomic<bool>>(true);
            _handheldPadAlive = alive;
            HandheldPad* pad = _handheldPad;
            // In the 128K menu and BASIC the back grips type the loaders, in a game the profile has them
            connect(_hostControllers, &HostControllers::menuKeysChanged, _handheldPad, &HandheldPad::SetTyping);
            _hostControllers->Service().SetUiTap([alive, pad](const controllers::ControlEvent& event) {
                if (!alive->load() || !pad->Takes(event.device, event.control))
                    return false;
                QCoreApplication* app = QCoreApplication::instance();
                if (app == nullptr)
                    return false;
                const QString device = QString::fromStdString(event.device);
                const QString control = QString::fromStdString(event.control);
                const float value = event.value;
                QMetaObject::invokeMethod(
                    app,
                    [alive, pad, device, control, value] {
                        if (alive->load())
                            pad->Feed(device, control, value);
                    },
                    Qt::QueuedConnection);
                return true;
            });
        }
#endif
    }

    // MIDI activity: hidden by default, Tools -> MIDI Activity
    _midiActivityWindow = new MidiActivityWindow();
    _midiActivityWindow->setBinding(m_binding);
    _dockingManager->addDockableWindow(_midiActivityWindow, Qt::BottomEdge);

    // FT812 Debug (line-budget-metrics.md §3.3): hidden by default, Debug -> FT812 Debug,
    // offered only while the machine has the VDAC2 card
    _ft812DebugWindow = new Ft812DebugWindow();
    _ft812DebugWindow->setBinding(m_binding);
    _ft812DebugWindow->setPictureGeometry(
        [this](QRect& global, double& firstRow, double& rows) {
            if (!_screenWrapper)
                return false;
            global = _screenWrapper->pictureGlobalRect();
            const QRectF source = _screenWrapper->pictureSourceRect();
            firstRow = source.top();
            rows = source.height();
            return !global.isEmpty() && rows > 0;
        },
        this);
    // A native child on macOS: it rides with the main window without lagging
    _dockingManager->addDockableWindow(_ft812DebugWindow, Qt::RightEdge, /*useNativeChildWindow=*/true);
    // Queued: the main window's own resize handling refits the picture first
    connect(_ft812DebugWindow, &Ft812DebugWindow::pictureGeometryChanged, this, [this]() { placeFt812DebugWindow(false); },
            Qt::QueuedConnection);
    connect(_ft812DebugWindow, &Ft812DebugWindow::visibilityChanged, this, [this](bool visible) {
        if (visible)  // after the layout settled
            QTimer::singleShot(0, this, [this]() { placeFt812DebugWindow(true); });
    });

    // Create and configure menu system
    // The files opened lately live in <user data>/recent-files.json (the core keeps the list; every plane shows it);
    // UNREAL_RECENT_FILES names another file, or "off" keeps it in memory (the verification scripts)
    {
        const QString recentEnv = qEnvironmentVariable("UNREAL_RECENT_FILES");
        std::string store = recentEnv.toStdString();
        if (store.empty())
            if (const std::string folder = FileHelper::GetUserDataFolder(""); !folder.empty())
                store = FileHelper::PathCombine(folder, "recent-files.json");
        std::string recentError;
        if (!store.empty() && store != "off" && !RecentFiles::Instance().SetStoreFile(store, &recentError))
            qWarning() << "Recent files:" << QString::fromStdString(recentError);
    }
    _menuManager = new MenuManager(this, ui->menubar, this);

    // Connect menu signals to handlers
    connect(_menuManager, &MenuManager::openFileRequested, this, &MainWindow::openFileDialog);
    connect(_menuManager, &MenuManager::openRecentFileRequested, this, [this](const QString& path) {
        if (!QFileInfo::exists(path))
        {
            QMessageBox::warning(this, tr("Recent Files"), tr("%1 is no longer there.").arg(path));
            return;
        }
        loadFile(path);
    });
    connect(_menuManager, &MenuManager::openSnapshotRequested, this, &MainWindow::openSnapshotDialog);
    connect(_menuManager, &MenuManager::openZXPolyRequested, this, &MainWindow::openZXPolyDialog);
    connect(_menuManager, &MenuManager::openTapeRequested, this, &MainWindow::openTapeDialog);
    connect(_menuManager, &MenuManager::openDiskRequested, this, &MainWindow::openDiskDialog);
    connect(_menuManager, &MenuManager::insertMediumRequested, this, &MainWindow::insertMediumDialog);
    connect(_menuManager, &MenuManager::importAudioTapeRequested, this, &MainWindow::handleImportAudioTapeRequested);
    connect(_menuManager, &MenuManager::stopRzxRequested, this, &MainWindow::handleStopRzxRequested);
    connect(_menuManager, &MenuManager::saveSnapshotRequested, this, &MainWindow::saveSnapshotDialog);
    connect(_menuManager, &MenuManager::saveDiskRequested, this, &MainWindow::saveDiskDialog);
    connect(_menuManager, &MenuManager::saveDiskAsTRDRequested, this, &MainWindow::saveDiskAsTRDDialog);
    connect(_menuManager, &MenuManager::saveDiskAsSCLRequested, this, &MainWindow::saveDiskAsSCLDialog);
    connect(_menuManager, &MenuManager::saveDiskAsUDIRequested, this, &MainWindow::saveDiskAsUDIDialog);
    connect(_menuManager, &MenuManager::startRequested, this, &MainWindow::handleStartEmulator);
    connect(_menuManager, &MenuManager::pauseRequested, this, &MainWindow::handlePauseEmulator);
    connect(_menuManager, &MenuManager::resumeRequested, this, &MainWindow::handleResumeEmulator);
    connect(_menuManager, &MenuManager::stopRequested, this, &MainWindow::handleStopEmulator);
    connect(_menuManager, &MenuManager::resetRequested, this, &MainWindow::resetEmulator);
    connect(_menuManager, &MenuManager::hardResetRequested, this, &MainWindow::hardResetEmulator);
    connect(_menuManager, &MenuManager::mniRequested, this, &MainWindow::requestMni);
    connect(_menuManager, &MenuManager::speedMultiplierChanged, this, &MainWindow::handleSpeedMultiplierChanged);
    connect(_menuManager, &MenuManager::turboModeToggled, this, &MainWindow::handleTurboModeToggled);
    connect(_menuManager, &MenuManager::tapeTrapsToggled, this, &MainWindow::handleTapeTrapsToggled);
    connect(_menuManager, &MenuManager::turboTapeToggled, this, &MainWindow::handleTurboTapeToggled);
    connect(_menuManager, &MenuManager::fastDiskToggled, this, &MainWindow::handleFastDiskToggled);
    connect(_menuManager, &MenuManager::autostartDisksToggled, this, &MainWindow::handleAutostartDisksToggled);
    connect(_menuManager, &MenuManager::contentionToggled, this, &MainWindow::handleContentionToggled);
    connect(_menuManager, &MenuManager::lowLatencyToggled, this, &MainWindow::handleLowLatencyToggled);
    connect(_menuManager, &MenuManager::frontPanelTurboToggled, this, &MainWindow::handleFrontPanelTurboToggled);
    connect(_menuManager, &MenuManager::frontPanelCpmToggled, this, &MainWindow::handleFrontPanelCpmToggled);
    // The bound instance can be removed by automation at any moment (the UI
    // unbinds one queued event later): both handlers go through a context lease
    connect(_menuManager, &MenuManager::machineMenuAboutToShow, this, [this] {
        if (const auto view = HostKeyboardMenu::Read(m_binding))
            _menuManager->setHostKeyboardRoute(view->route, view->effective, view->ps2Controller, view->controller);
    });
    connect(_menuManager, &MenuManager::hostKeyboardRouteRequested, this, [this](const QString& route) {
        std::string error;
        const auto view = HostKeyboardMenu::Request(m_binding, route, error);
        if (!error.empty())
            statusBar()->showMessage(tr("Host keyboard: %1").arg(QString::fromStdString(error)), 5000);
        if (view)
            _menuManager->setHostKeyboardRoute(view->route, view->effective, view->ps2Controller, view->controller);
    });
    _menuManager->setAutostartDisksChecked(_autostartDisks);
    _menuManager->setCommandKeyToGuestChecked(KeyboardManager::commandKeyToGuest());
    connect(_menuManager, &MenuManager::commandKeyToGuestToggled, this, [](bool on) {
        // A Command key held as the GUI key still goes up on its own release or the next focus change
        KeyboardManager::setCommandKeyToGuest(on);
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        settings.setValue("Keyboard/MacCommandKey", on ? "gui" : "host");
    });
    connect(_menuManager, &MenuManager::stepInRequested, this, &MainWindow::handleStepIn);
    connect(_menuManager, &MenuManager::stepOverRequested, this, &MainWindow::handleStepOver);
    connect(_menuManager, &MenuManager::stepOutRequested, this, &MainWindow::handleStepOut);
    connect(_menuManager, &MenuManager::runToCursorRequested, this, &MainWindow::handleRunToCursor);
    connect(_menuManager, &MenuManager::toggleBreakpointRequested, this, &MainWindow::handleToggleBreakpoint);
    connect(_menuManager, &MenuManager::clearAllBreakpointsRequested, this, &MainWindow::handleClearAllBreakpoints);
    connect(_menuManager, &MenuManager::showBreakpointsRequested, this, &MainWindow::handleShowBreakpoints);
    connect(_menuManager, &MenuManager::showRegistersRequested, this, &MainWindow::handleShowRegisters);
    connect(_menuManager, &MenuManager::showMemoryRequested, this, &MainWindow::handleShowMemory);
    connect(_menuManager, &MenuManager::debuggerToggled, this, &MainWindow::handleDebuggerToggled);
    connect(_menuManager, &MenuManager::externalDebuggerRequested, this, &MainWindow::handleExternalDebuggerRequested);
    connect(_menuManager, &MenuManager::logWindowToggled, this, &MainWindow::handleLogWindowToggled);
    connect(_menuManager, &MenuManager::tapeManagerToggled, this, &MainWindow::handleTapeManagerToggled);
    // Keep the menu check state in sync when the window closes via its own close box
    connect(tapeManagerWindow, &TapeManagerWindow::visibilityChanged, _menuManager, &MenuManager::setTapeManagerChecked);
    connect(_menuManager, &MenuManager::mediaPanelToggled, this, &MainWindow::handleMediaPanelToggled);
    connect(mediaPanelWindow, &MediaPanelWindow::visibilityChanged, _menuManager, &MenuManager::setMediaPanelChecked);
    connect(_menuManager, &MenuManager::networkWindowToggled, this, &MainWindow::handleNetworkWindowToggled);
    connect(networkWindow, &NetworkWindow::visibilityChanged, _menuManager, &MenuManager::setNetworkWindowChecked);
    connect(_menuManager, &MenuManager::slotsWindowToggled, this, &MainWindow::handleSlotsWindowToggled);
    connect(_menuManager, &MenuManager::nextLayersToggled, this, &MainWindow::handleNextLayersToggled);
    connect(_nextLayersWindow, &NextLayersWindow::visibilityChanged, _menuManager, &MenuManager::setNextLayersChecked);
    connect(_menuManager, &MenuManager::osdKeyboardToggled, this, &MainWindow::handleOsdKeyboardToggled);
    connect(_osdKeyboardWindow, &OsdKeyboardWindow::visibilityChanged, _menuManager, &MenuManager::setOsdKeyboardChecked);
    // Handheld mode: the shown keyboard takes the pads
    if (handheld::IsHandheldMode())
    {
        connect(_osdKeyboardWindow, &OsdKeyboardWindow::visibilityChanged, this, &MainWindow::updateHandheldGrab);
        // No mouse pointer at all: Steam draws its own for the trackpads, the emulator's would show over the picture
        QApplication::setOverrideCursor(Qt::BlankCursor);
    }
    connect(_slotsWindow, &SlotsWindow::visibilityChanged, _menuManager, &MenuManager::setSlotsWindowChecked);
    connect(_menuManager, &MenuManager::midiActivityToggled, this, &MainWindow::handleMidiActivityToggled);
    connect(_midiActivityWindow, &MidiActivityWindow::visibilityChanged, _menuManager, &MenuManager::setMidiActivityChecked);
    connect(_menuManager, &MenuManager::trafficWindowToggled, this, &MainWindow::handleTrafficWindowToggled);
    connect(trafficWindow, &TrafficWindow::visibilityChanged, _menuManager, &MenuManager::setTrafficWindowChecked);
    connect(trafficWindow, &TrafficWindow::seeked, this, &MainWindow::refreshViewport);
    connect(_menuManager, &MenuManager::ft812DebugToggled, this, &MainWindow::handleFt812DebugToggled);
    connect(_ft812DebugWindow, &Ft812DebugWindow::visibilityChanged, _menuManager, &MenuManager::setFt812DebugChecked);
    connect(_menuManager, &MenuManager::fullScreenToggled, this, &MainWindow::handleFullScreenShortcut);
    connect(_menuManager, &MenuManager::scaleRequested, this, &MainWindow::handleScaleRequested);
    connect(_menuManager, &MenuManager::screenshotRequested, this, &MainWindow::handleScreenshotRequested);
    connect(_menuManager, &MenuManager::saveScreenshotRequested, this, &MainWindow::handleSaveScreenshotRequested);
    connect(_menuManager, &MenuManager::intParametersRequested, this, &MainWindow::handleIntParametersRequested);
    connect(_menuManager, &MenuManager::audioSettingsRequested, this, &MainWindow::handleAudioSettingsRequested);
    connect(_menuManager, &MenuManager::temporalEffectsRequested, this, &MainWindow::handleTemporalEffectsRequested);
    connect(_menuManager, &MenuManager::videoSyncToggled, this, &MainWindow::handleVideoSyncToggled);
    connect(_menuManager, &MenuManager::videoSyncWindowRequested, this, &MainWindow::handleVideoSyncWindowRequested);
    connect(_menuManager, &MenuManager::hudSettingsRequested, this, &MainWindow::handleHudSettingsRequested);
    connect(_menuManager, &MenuManager::overscanModeToggled, this, &MainWindow::handleOverscanModeToggled);
    connect(_menuManager, &MenuManager::viewportChanged, this, &MainWindow::handleViewportChanged);
    connect(_menuManager, &MenuManager::integerScaleToggled, this, [this](bool on) {
        WindowDisplayChange change;
        change.integerScale = on;
        applyWindowDisplay(change);
        schedulePublishWindowDisplay();
    });
    connect(_menuManager, &MenuManager::pictureViewChanged, this, [this](int mode) {
        WindowDisplayChange change;
        change.view = PictureView::NameOf(static_cast<PictureView::Mode>(mode));
        applyWindowDisplay(change);
        schedulePublishWindowDisplay();
        saveViewSettings();
    });
    connect(_menuManager, &MenuManager::machineModelChangeRequested, this, &MainWindow::handleMachineModelChangeRequested);
    // The title names the running configuration: "unreal-ng — ATM-Turbo 2+ v7.10 512K"
    connect(_menuManager, &MenuManager::currentMachineChanged, this, [this](const QString& machine) {
        setWindowTitle(machine.isEmpty() ? QStringLiteral("unreal-ng[*]") : QStringLiteral("unreal-ng[*] — %1").arg(machine));
    });
    connect(_menuManager, &MenuManager::zxpolyConfigurationRequested, this,
            &MainWindow::handleZXPolyConfigurationRequested);
#ifdef ENABLE_RECORDING
    connect(_menuManager, &MenuManager::videoRecordingRequested, this, &MainWindow::handleVideoRecordingRequested);
    connect(_menuManager, &MenuManager::blackBoxToggled, this, &MainWindow::handleBlackBoxSettingChanged);
    connect(_menuManager, &MenuManager::blackBoxMinutesChanged, this, &MainWindow::handleBlackBoxSettingChanged);
    connect(_menuManager, &MenuManager::videoRecordingDialogRequested, this, &MainWindow::openAdvancedRecordingDialog);
    connect(_menuManager, &MenuManager::quickRecordRequested, this, &MainWindow::handleQuickRecord);
#endif

    // Create the transport toolbar (reuses menu actions where they exist)
    _toolBarManager = new ToolBarManager(this, _menuManager, this);
    _toolBarManager->setMouseCapture(_screenWrapper ? _screenWrapper->mouseCapture() : nullptr);
    connect(_menuManager, &MenuManager::toolBarToggled, this, &MainWindow::handleToolBarToggled);
    connect(_toolBarManager, &ToolBarManager::startOrResumeRequested, this, &MainWindow::handleStartOrResumeRequested);
    connect(_toolBarManager, &ToolBarManager::pauseRequested, this, &MainWindow::handlePauseEmulator);
    connect(_toolBarManager, &ToolBarManager::restartRequested, this, &MainWindow::handleRestartRequested);
    // Automation sessions: everything is locked while one holds the machine, except taking control back and the
    // view (full screen) and leaving the application
    _remoteControl = new RemoteControlGuard(this);
    _remoteControl->exempt(_toolBarManager->takeBackAction());
    _remoteControl->exempt(_toolBarManager->allowAgainAction());
    _remoteControl->exempt(_menuManager->fullScreenAction());
    _remoteControl->exempt(_menuManager->exitAction());
    // Companion clients (docs/inprogress/2026-10-16-companion-client): pairing is approved here; listing and revoking
    // stay possible during a session (revoking only takes power away)
    _remoteControl->exempt(_menuManager->companionsAction());
    _remoteControl->exempt(_menuManager->streamDeckAction());
    // Tools > Video Synchronization only shows how the frames reach the display (its switch is locked in the window)
    _remoteControl->exempt(_menuManager->videoSyncWindowAction());
    _companions = new CompanionController(this);
    connect(_menuManager, &MenuManager::controllersRequested, this, [this] {
        if (_controllersDialog)
        {
            _controllersDialog->show();
            _controllersDialog->raise();
            _controllersDialog->activateWindow();
        }
    });
    connect(_menuManager, &MenuManager::companionsRequested, _companions, &CompanionController::showCompanionsDialog);
    // The Stream Deck daemon (Stream Deck integration daemon.md §7): started when a deck is attached, watched,
    // restarted; Tools > Stream Deck... shows it, pairs it, sets its decks
    _streamDeckSupervision = new StreamDeckSupervision(this);
    _streamDeckDialog = new StreamDeckDialog(_companions, this);
    connect(_menuManager, &MenuManager::streamDeckRequested, this, [this] {
        _streamDeckDialog->show();
        _streamDeckDialog->raise();
        _streamDeckDialog->activateWindow();
    });
    connect(_streamDeckDialog, &StreamDeckDialog::surfacesRequested, _menuManager, &MenuManager::controllersRequested);
    connect(_companions, &CompanionController::toastRequested, this, [this](const QString& title, const QString& body) {
        if (statusBar())
            statusBar()->showMessage(title + QStringLiteral(": ") + body, 8000);
        if (!_hudModel)
            return;
        HudToastRequest toast;
        toast.title = title.toStdString();
        toast.icon = "remote";
        toast.body = body.toStdString();
        toast.dedupKey = "companion";
        _hudModel->notify(toast);
    });
    _remoteControl->exempt(_fullScreenShortcut);
    for (QObject* widget : _toolBarManager->remoteControlWidgets())
        _remoteControl->exempt(widget);
    connect(_toolBarManager, &ToolBarManager::takeBackControlRequested, _remoteControl, &RemoteControlGuard::takeBack);
    connect(_toolBarManager, &ToolBarManager::allowRetakeRequested, _remoteControl, &RemoteControlGuard::allowAgain);
    // The bar takes its row from the picture's height: the window grows by it (and back), the picture keeps its zoom.
    // At once, the screen presenting none of the steps: the bar in and the window not grown yet is a smaller space for
    // a refresh, the picture at its zoom (half the size at 2x with integer scaling)
    connect(_toolBarManager, &ToolBarManager::remoteBarShownChanged, this, [this](bool shown) {
        if (!shown)
            _remoteControlAnnounced.clear();  // the client's next session is news again
        if (_screenWrapper)
            _screenWrapper->holdPresents(true);
        refitWindowToPicture();
        if (_screenWrapper)
            _screenWrapper->holdPresents(false);
    });
    connect(_remoteControl, &RemoteControlGuard::sessionChanged, this, [this](bool active) {
        updateRemoteControlUi();
        if (!active)
            updateMenuStates();  // the controls the lock gave back follow the machine's state again
    });
    connect(_remoteControl, &RemoteControlGuard::controlTakenBack, this, [this](const QString& who) {
        if (_toolBarManager)
            _toolBarManager->noteControlTakenBack(who);
        _remoteControlAnnounced.clear();  // the client coming back (allowed again) is news
        updateRemoteControlUi();
        if (statusBar())
            statusBar()->showMessage(tr("Control taken back from %1").arg(who), 10000);
        if (!_hudModel)
            return;
        HudToastRequest toast;
        toast.title = tr("Control taken back").toStdString();
        toast.icon = "remote";
        toast.body = tr("%1 was told and may not take control again for a while (the toolbar: Allow Automation "
                        "Again)")
                         .arg(who)
                         .toStdString();
        toast.dedupKey = "remote-control";
        _hudModel->notify(toast);
    });
    connect(_toolBarManager, &ToolBarManager::ttdToggled, this, &MainWindow::handleTtdToggled);
#ifdef ENABLE_RECORDING
    connect(_toolBarManager, &ToolBarManager::recordingToggled, this, &MainWindow::handleVideoRecordingToggled);
#endif
    _toolBarManager->restoreSettings();

    _ttdWidget = new TtdWidget(this);
    _ttdWidget->setVisible(false);
    connect(_ttdWidget, &TtdWidget::viewportRefreshRequested, this, &MainWindow::refreshViewport);
    ui->verticalLayout->insertWidget(0, _ttdWidget);
    connect(_ttdWidget, &TtdWidget::heightChanged, this, &MainWindow::adjustWindowHeightForTtdWidget);
    connect(_ttdWidget, &TtdWidget::visibilityChanged, this, [this](bool visible) {
        if (_toolBarManager && _toolBarManager->ttdAction())
        {
            QAction* act = _toolBarManager->ttdAction();
            if (act->isChecked() != visible)
            {
                act->setChecked(visible);
            }
        }
    });
    // The debugger's branch drop-down: "Show in the TTD panel" opens the panel with its Branches row
    connect(debuggerWindow, &DebuggerWindow::showInTtdPanelRequested, this, [this]() {
        handleTtdToggled(true);
        _ttdWidget->showBranches();
        raise();
        activateWindow();
    });
    // The NeoGS SD card pane's "Open media panel" (gs-debugger N8): the media panel shown on the card's slot
    connect(debuggerWindow, &DebuggerWindow::mediaPanelRequested, this, [this](const QString& slot) {
        if (!mediaPanelWindow)
            return;
        handleMediaPanelToggled(true);
        mediaPanelWindow->focusSlot(slot.toStdString());
        mediaPanelWindow->raise();
        mediaPanelWindow->activateWindow();
    });
    // The surfaces' context (control surfaces architecture.md §6): the debugger's panes and the TTD panel set it
    _hostControllers->SetContextWidgets(debuggerWindow->contextPanes(), _ttdWidget);
    connect(_ttdWidget, &TtdWidget::visibilityChanged, _hostControllers, &HostControllers::OnTtdPanelVisible);
    connect(_ttdWidget, &TtdWidget::recordingStateChanged, this, [this](bool isRecording) {
        if (_toolBarManager)
        {
            _toolBarManager->setTtdRecordingActive(isRecording);
        }
    });

#ifdef ENABLE_RECORDING
    _recordingWidget = new RecordingWidget(this, this);
    _recordingWidget->setVisible(false);
    ui->verticalLayout->insertWidget(0, _recordingWidget);
    connect(_recordingWidget, &RecordingWidget::heightChanged, this, &MainWindow::adjustWindowHeightForRecordingWidget);
    connect(_recordingWidget, &RecordingWidget::visibilityChanged, this, [this](bool visible) {
        if (_menuManager && _menuManager->videoRecordingAction())
        {
            QAction* act = _menuManager->videoRecordingAction();
            if (act->isChecked() != visible)
            {
                act->setChecked(visible);
            }
        }
    });
    connect(_recordingWidget, &RecordingWidget::recordingStateChanged, this, [this](bool isRecording) {
        if (_toolBarManager)
        {
            _toolBarManager->setVideoRecordingActive(isRecording);
        }
    });
    connect(_menuManager, &MenuManager::recordingStateChanged, this, [this](bool isRecording) {
        if (_toolBarManager)
        {
            _toolBarManager->setVideoRecordingActive(isRecording);
        }
    });
    connect(_recordingWidget, &RecordingWidget::advancedSettingsRequested, this, &MainWindow::openAdvancedRecordingDialog);
#endif

    // Register top banner widgets into the mutually exclusive collection.
    // Unreal-NG uses a mutually exclusive panel policy for top-docked control banners
    // (Time Travel Debugging timeline, Recording controls, and future tools).
    // When any registered panel is expanded, any other currently open banner panel
    // auto-closes immediately so that only one banner occupies the top slot at any time.
    // Future panels can be added simply by calling registerExclusiveTopPanelHelper(panel).
    registerExclusiveTopPanelHelper(_ttdWidget);
#ifdef ENABLE_RECORDING
    registerExclusiveTopPanelHelper(_recordingWidget);
#endif

    // Create the status bar (device LEDs + FPS)
    _statusBarManager = new StatusBarManager(this, _menuManager, this);
    _statusBarManager->setControllers(_hostControllers);
    if (QMenu* controllers = _menuManager->machineControllersMenu())
        connect(controllers, &QMenu::aboutToShow, this,
                [this, controllers] { controllersmenu::Fill(controllers, _hostControllers); });
    if (QMenu* transfer = _menuManager->machineTransferMenu())
        connect(transfer, &QMenu::aboutToShow, this, [this, transfer] {
            StateTransferChoices::Fill(transfer, _emulator ? _emulator->GetId() : std::string(),
                                       [this](const StateTransferRequest& request) { transferMachineState(request); });
        });
    // ui-ux.md §8: the DEBUG tag in the HUD as well, while the HUD is on
    connect(_statusBarManager, &StatusBarManager::controllerDebugLayerChanged, this, [this](bool held) {
        if (!_hudModel)
            return;
        if (held)
            _hudModel->setIndicator("controllers-debug", HudState::Alert, tr("DEBUG").toStdString(),
                                    tr("pad").toStdString());
        else
            _hudModel->clearIndicator("controllers-debug");
    });
    connect(_statusBarManager, &StatusBarManager::controllersRequested, this, [this] {
        _controllersDialog->show();
        _controllersDialog->raise();
        _controllersDialog->activateWindow();
    });
    // The surfaces driving this window, with Pin here / Unpin (targeting.md T-2); hidden while none is connected
    statusBar()->insertPermanentWidget(0, new SurfaceStatusIcon(_surfaceTargets, statusBar()));
    connect(_menuManager, &MenuManager::statusBarToggled, this, &MainWindow::handleStatusBarToggled);
    connect(_menuManager, &MenuManager::hudOverlayToggled, this, &MainWindow::handleHudOverlayToggled);
    connect(_menuManager, &MenuManager::gpuAccelerationToggled, this, &MainWindow::handleGpuAccelerationToggled);
    connect(_menuManager, &MenuManager::rendererChanged, this, &MainWindow::handleRendererChanged);
    connect(_menuManager, &MenuManager::crtEffectsToggled, this, &MainWindow::handleCrtEffectsToggled);
    connect(_menuManager, &MenuManager::crtProfileChanged, this, &MainWindow::handleCrtProfileChanged);
    connect(_menuManager, &MenuManager::crtShaderChanged, this, &MainWindow::handleCrtShaderChanged);
    connect(_menuManager, &MenuManager::temporalBlendingToggled, this, &MainWindow::handleTemporalBlendingToggled);

    // Set GPU acceleration menu state
    bool gpuAvailable = DeviceScreenWrapper::isGPUAvailable();
    _menuManager->setGpuAccelerationAvailable(gpuAvailable);
    _menuManager->setGpuAccelerationChecked(_screenWrapper->isGPUAccelerated());
    updateRendererMenu();
#ifdef ENABLE_RECORDING
    UiGpuAcceleration() = _screenWrapper->isGPUAccelerated();  // recording follows View > GPU acceleration
#endif
    _menuManager->setCrtEffectsEnabled(true);
    _menuManager->setCustomShadersEnabled(_screenWrapper->isGPUAccelerated());

    _statusBarManager->restoreSettings();

    // The picture as the user left it (View/*); the automation's published copy follows every change from here on
    restoreViewSettings();
    connectWindowDisplayPublishing();

    // Bring application window to foreground
    this->raise();

    // Enable Drag'n'Drop
    setAcceptDrops(true);

    // Enable event filter to passthrough keyboard events to DeviceScreen
    contentFrame->installEventFilter(this);
    this->installEventFilter(this);

    // Store original window geometry before going fullscreen / maximized
    _normalGeometry = normalGeometry();

    // Initialize platform-specific settings
#ifdef Q_OS_MAC
    initializePlatformMacOS();
#elif defined(Q_OS_WIN)
    initializePlatformWindows();
#else
    initializePlatformLinux();
#endif

    // Subscribe to global emulator instance lifecycle events (so UI can detect CLI/WebAPI-started instances)
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    Observer* observerInstance = static_cast<Observer*>(this);

    ObserverCallbackMethod createCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorInstanceCreated);
    messageCenter.AddObserver(NC_EMULATOR_INSTANCE_CREATED, observerInstance, createCallback);

    ObserverCallbackMethod destroyCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorInstanceDestroyed);
    messageCenter.AddObserver(NC_EMULATOR_INSTANCE_DESTROYED, observerInstance, destroyCallback);

    ObserverCallbackMethod selectionCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorSelectionChanged);
    messageCenter.AddObserver(NC_EMULATOR_SELECTION_CHANGED, observerInstance, selectionCallback);

    // An instance announced before it runs is not adopted then (tryAdoptRemainingEmulator() takes running ones only):
    // its start is the second chance, or the window stays empty for its whole life
    ObserverCallbackMethod startedCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleAnyEmulatorStarted);
    messageCenter.AddObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, startedCallback);

    ObserverCallbackMethod runControlCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleRunControlChanged);
    messageCenter.AddObserver(NC_RUN_CONTROL_CHANGED, observerInstance, runControlCallback);

    ObserverCallbackMethod featureCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleFeatureChanged);
    messageCenter.AddObserver(NC_FEATURE_CHANGED, observerInstance, featureCallback);

    qDebug() << "MainWindow: Subscribed to global instance lifecycle events";

    // Check if there's already a running emulator instance (started before UI)
    {
        QPointer<MainWindow> guard(this);
        QTimer::singleShot(100, this, [guard]() {
            if (!guard)
                return;
            auto emulatorIds = guard->_emulatorManager->GetEmulatorIds();
            if (!emulatorIds.empty() && !guard->_emulator)
            {
                // Adopt the first running emulator
                auto emulator = guard->_emulatorManager->GetEmulator(emulatorIds[0]);
                if (emulator)
                {
                    qDebug() << "MainWindow: Found existing emulator instance, binding to it...";
                    // Trigger the bind via the normal handler
                    SimpleTextPayload payload(emulatorIds[0]);
                    Message msg(0, &payload, false);  // topic id 0, don't cleanup payload (it's on stack)
                    guard->handleEmulatorInstanceCreated(0, &msg);
                }
            }
        });
    }

    // UNREAL_QT_STRESS_WINDOWS (sanitizer stress, tools/sanitize/stress_round.sh --busy-gui): open the listed windows
    // at startup so their refresh paths run while instances are created and removed. They stay open across rebinds
    if (const QString windows = qEnvironmentVariable("UNREAL_QT_STRESS_WINDOWS"); !windows.isEmpty())
    {
        QPointer<MainWindow> guard(this);
        QTimer::singleShot(500, this, [guard, windows]() {
            if (guard)
                guard->openStressWindows(windows);
        });
    }

#ifdef ENABLE_AUTOMATION

    // Delay automation modules start, so the main thread is not blocked, and automation is fully initialized
    // Otherwise race conditions
    // TODO: implement proper waiting until automation is fully initialized
    {
        QPointer<MainWindow> guard(this);
        QTimer::singleShot(300, this, [guard]() {
            if (!guard)
                return;
            if (guard->_automation)
            {
                guard->_automation->start();
            }
        });
    }

#endif

    /// region <Debug>

    /// endregion </Debug>
}

MainWindow::~MainWindow()
{
    unwatchDisplayChanges();
    setAcceptDrops(false);
    _guiActions.reset();  // the GUI actions leave the core registry before the windows they drive
    WindowView::SetProvider(nullptr);  // the automation's "window" screenshots end with the window

    // Clean up automation resources first
    cleanupAutomation();

    // Unsubscribe from ALL message bus events (safety measure in case closeEvent wasn't called)
    unsubscribeFromMessageBus();

    // Deinit audio subsystem
    if (_soundManager)
    {
        QMutexLocker locker(&_audioMutex);
        if (_audioInitialized)
        {
            _soundManager->stop();
            _soundManager->deinit();
            _audioInitialized = false;
            _audioStarted = false;
        }
        delete _soundManager;
        _soundManager = nullptr;
    }

    if (debuggerWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(debuggerWindow);
        debuggerWindow->hide();
        delete debuggerWindow;
    }

    if (logWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(logWindow);
        logWindow->hide();
        delete logWindow;
    }

    if (tapeManagerWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(tapeManagerWindow);
        tapeManagerWindow->hide();
        delete tapeManagerWindow;
    }

    if (mediaPanelWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(mediaPanelWindow);
        mediaPanelWindow->hide();
        delete mediaPanelWindow;
    }

    delete _controllerToast;
    _controllerToast = nullptr;
    delete _streamDeckDialog;
    _streamDeckDialog = nullptr;
    delete _streamDeckSupervision;  // the daemon's lease goes back: it ends unless the studio still holds it
    _streamDeckSupervision = nullptr;
    delete _controllersDialog;
    _controllersDialog = nullptr;
    if (_statusBarManager)
        _statusBarManager->setControllers(nullptr);  // its 200 ms refresh still runs until the event loop ends
    // The handheld UI's input tap: no event reaches the pad any more, a post on its way finds it gone
    if (_handheldPadAlive)
        _handheldPadAlive->store(false);
#ifdef ENABLE_CONTROLLERS
    if (_hostControllers)
        _hostControllers->Service().SetUiTap({});
#endif
    delete _hostControllers;
    _hostControllers = nullptr;

    if (networkWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(networkWindow);
        networkWindow->hide();
        delete networkWindow;
    }

    if (trafficWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(trafficWindow);
        trafficWindow->hide();
        delete trafficWindow;
    }

    if (_ft812DebugWindow != nullptr)
    {
        _dockingManager->removeDockableWindow(_ft812DebugWindow);
        _ft812DebugWindow->hide();
        delete _ft812DebugWindow;
        _ft812DebugWindow = nullptr;
    }

    if (_screenWrapper != nullptr)
        delete _screenWrapper;

    // Clean up menu manager (must be before dockingManager)
    if (_menuManager)
    {
        delete _menuManager;
        _menuManager = nullptr;
    }

    // The view closes before its binding: `view:` pins on it fall back to following
    delete _surfaceTargets;
    _surfaceTargets = nullptr;

    // Clean up binding (must be before ui)
    if (m_binding)
    {
        delete m_binding;
        m_binding = nullptr;
    }

    if (_dockingManager)
        delete _dockingManager;

    delete ui;
}

// endregion </Constructors / destructors>

// region <QWidget events override>

/// QWidget event called after windows is shown
void MainWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);

    if (_screenWrapper && ui->contentFrame) {
        // Largest aspect-conforming geometry inside the content frame,
        // centered - grow-capable, no deferred re-centering needed
        _screenWrapper->fitToParent();
    }

    // First show: size the window so the screen is displayed at 2x, once the
    // menu bar / toolbar / status bar have been laid out and their heights are known
    if (!_initialFitDone)
    {
        _initialFitDone = true;
        QTimer::singleShot(0, this, [this]() { fitWindowToScreen(_startScale); });
        watchDisplayChanges();  // the GPU and the displays may come and go (a remote session, a monitor, an adapter)

        // Turbo render cap follows the display we are on (and moves with the window)
        applyDisplayRefreshRate();
        if (QWindow* handle = windowHandle())
            connect(handle, &QWindow::screenChanged, this, [this](QScreen*) {
                applyDisplayRefreshRate();
                updateScreenMinimumSize();  // another scale: the whole zoom takes other device pixels
                refitWindowToPicture();
            });
    }
}

void MainWindow::applyDisplayRefreshRate()
{
    _displayRefresh = DisplayRefreshRate::query(screen());
    if (_emulator)
    {
        if (MainLoop* mainLoop = _emulator->GetMainLoop())
            mainLoop->SetTurboRenderMaxFps(_displayRefresh.renderCapHz());
    }
    qDebug() << "Display refresh:" << _displayRefresh.currentHz << "Hz, cap" << _displayRefresh.renderCapHz()
             << "Hz, VRR" << _displayRefresh.variable << "(" << _displayRefresh.source << ")";
}

QSize MainWindow::pictureNativeSize() const
{
    // The screen draws a machine's raster in the CRT frame's 352:288 shape (wide framebuffers - TS-Conf 720x288, Profi
    // 608x288 - are stretched into it): the window is sized for that frame, as DisplayGeometry defines it
    QSize source(DisplayGeometry::kReferenceWidth, DisplayGeometry::kReferenceHeight);
    if (_screenWrapper)
    {
        const QSize shown = _screenWrapper->pictureSourceRect().size().toSize();
        if (shown.width() > 0 && shown.height() > 0)
            source = shown;

        // A video card's picture (the VDAC2's FT812, VGA modes) has square pixels: the window takes its own size
        if (_screenWrapper->pictureAspect() > 0.0f)
            return source;
    }

    const DisplayGeometry::Size frame = DisplayGeometry::DisplayFrame(static_cast<uint16_t>(source.width()),
                                                                      static_cast<uint16_t>(source.height()));
    // A framebuffer with two dots per ZX pixel on both axes (the Next's 720x576: its 360x288 HDMI picture doubled) is shown at 1x the
    // size of a ZX raster, so View > Scale steps as on a 128K (1x 360x295, 2x the framebuffer 1:1). Otherwise its 1x is already 720x590
    // and the larger scales do not fit a 1080p display: fitWindowToScreen drops them back to 1x and the window does not change
    int dots = 1;
    if (EmulatorContext* context = m_binding ? m_binding->context() : nullptr; context && context->pScreen)
    {
        const FramebufferDescriptor& fb = context->pScreen->GetNativeFramebufferDescriptor();
        const int byWidth = (fb.width + DisplayGeometry::kReferenceWidth / 2) / DisplayGeometry::kReferenceWidth;
        const int byHeight = (fb.height + DisplayGeometry::kReferenceHeight / 2) / DisplayGeometry::kReferenceHeight;
        dots = std::max(1, std::min(byWidth, byHeight));
    }
    return QSize(frame.width / dots, frame.height / dots);
}

void MainWindow::updateScreenMinimumSize()
{
    if (!ui->contentFrame)
        return;

    // 1x in whole device pixels: at 125 % that is 352 device columns (282 logical), not 352 logical (440, 1.25 each)
    QSize minimum = PictureFit::LogicalForZoom(pictureNativeSize(), 1, devicePixelRatioF());
    if (QScreen* scr = screen())
        minimum = minimum.boundedTo(scr->availableGeometry().size() - windowChrome());  // never beyond the display
    ui->contentFrame->setMinimumSize(minimum);
}

QSize MainWindow::windowChrome()
{
    // Right after a resize() the content frame still has its old size until the layout runs: measure after it did
    if (QLayout* mainLayout = layout())
        mainLayout->activate();
    if (QWidget* central = centralWidget())
    {
        if (QLayout* centralLayout = central->layout())
            centralLayout->activate();
    }

    const QSize measured = size() - ui->contentFrame->size();
    if (measured.width() >= 0 && measured.height() >= 0)
        _chrome = measured;
    return _chrome;  // a window not laid out yet gives nonsense: the last sane one stands
}

void MainWindow::fitWindowToScreen(int scale)
{
    if (!_screenWrapper || !ui->contentFrame || isFullScreen() || isMaximized())
        return;
    ++_windowFitSerial;  // a geometry restore scheduled before this fit is stale now

    // The minimum is 1x in whole device pixels at this display's scale (the .ui's 352x288 is 1x at 100 % only)
    updateScreenMinimumSize();
    const QSize native = pictureNativeSize();
    // A whole zoom is a whole number of device pixels per source pixel on a scaled desktop too (PictureFit)
    const qreal dpr = devicePixelRatioF();

    // Keep the window on screen: the zoom drops to the largest whole one that fits
    int fitted = scale;
    if (QScreen* scr = screen())
    {
        const QSize available = scr->availableGeometry().size() - windowChrome();
        while (fitted > 1)
        {
            const QSize picture = PictureFit::LogicalForZoom(native, fitted, dpr);
            if (picture.width() <= available.width() && picture.height() <= available.height())
                break;
            --fitted;
        }
    }
    _zoomFactor = fitted;

    // The toolbar and the status bar may lay out a pixel taller at the new width (fractional scaling rounds each bar):
    // a second pass with the chrome the first one produced, so the screen area is the picture's to the pixel
    for (int pass = 0; pass < 2; ++pass)
    {
        const QSize target = PictureFit::LogicalForZoom(native, fitted, dpr) + windowChrome();
        if (pass > 0 && target == size())
            break;
        _fitTarget = target;
        _fitClock.start();
        resize(_fitTarget);
    }
}

void MainWindow::registerWindowView()
{
    // The instance the screen shows, asked on the GUI thread; a guarded pointer, as a queued grab may outlive the window
    QPointer<MainWindow> window(this);
    auto shownEmulatorId = [window]() -> std::string {
        if (!window || !window->_emulator)
            return {};
        return window->_emulator->GetId();
    };
    auto display = [window](const WindowDisplayChange* change, WindowDisplaySettings& out, std::string& error) {
        if (!window || !window->_screenWrapper)
        {
            error = "The window is closed";
            return false;
        }
        if (change)
            window->applyWindowDisplay(*change);
        out = window->windowDisplaySettings();
        if (change)
            window->publishWindowDisplay();  // the toggles read it at once
        return true;
    };
#ifdef ENABLE_RECORDING
    auto record = [window](WindowViewProvider::RecordAction action, const WindowRecordingRequest* request,
                           WindowRecordingStatus& out, std::string& error) {
        if (!window)
        {
            error = "The window is closed";
            return false;
        }
        WindowRecorder* recorder = window->windowRecorder();
        switch (action)
        {
            case WindowViewProvider::RecordAction::Start:
                return recorder->start(window->_screenWrapper, window->_emulator, *request, out, error);
            case WindowViewProvider::RecordAction::Stop:
                return recorder->stop(out, error);
            case WindowViewProvider::RecordAction::Status:
                recorder->status(out);
                return true;
        }
        return false;
    };
#else
    auto record = [](WindowViewProvider::RecordAction, const WindowRecordingRequest*, WindowRecordingStatus&,
                     std::string& error) {
        error = "recording support is disabled in this build (ENABLE_RECORDING=OFF)";
        return false;
    };
#endif
    auto parameters = [window](const CrtParameterChange* change, CrtParameters& out, std::string& error) {
        if (!window || !window->_screenWrapper)
        {
            error = "The window is closed";
            return false;
        }
        if (change)
            window->applyCrtParameters(*change);
        out = window->crtParameters();
        if (change)
            window->publishWindowDisplay();
        return true;
    };
    WindowView::SetProvider(std::make_shared<WindowViewProvider>(_screenWrapper, shownEmulatorId, display, parameters,
                                                                  record));
    schedulePublishWindowDisplay();
}

// windowDisplaySettings / applyWindowDisplay and the rest of the window's automation: mainwindow_picture.cpp

void MainWindow::scheduleRefit()
{
    // Once the layout has the change: they arrive in bursts (a video mode, then its crop)
    if (_refitPending)
        return;
    _refitPending = true;
    QTimer::singleShot(0, this, [this]() {
        _refitPending = false;
        refitWindowToPicture();
    });
}

void MainWindow::refitWindowToPicture()
{
    if (_userResizedWindow || !_initialFitDone || !_screenWrapper || !ui->contentFrame || isFullScreen() ||
        isMaximized())
        return;

    const QSize native = pictureNativeSize();
    // The zoom in whole device pixels per source pixel (PictureFit): on a scaled desktop the logical size covers them
    const qreal dpr = devicePixelRatioF();
    const QSizeF zoomed(PictureFit::LogicalForZoom(native, static_cast<int>(std::lround(_zoomFactor)), dpr));

    // The window cannot go below the width its toolbar needs, and the toolbar wraps (changing the chrome's height)
    // at the width we pick: two passes, the second with the chrome the first one produced
    for (int pass = 0; pass < 2; ++pass)
    {
        const QSize chrome = windowChrome();
        QSizeF picture = zoomed;

        // Larger than the display: shrink; smaller than the window's minimum (the toolbar's width): grow - the aspect
        // ratio kept, to a whole number of device pixels per source pixel while one fits (PictureFit)
        if (QScreen* scr = screen())
        {
            const QSize available = scr->availableGeometry().size() - chrome;
            if (picture.width() > available.width() || picture.height() > available.height())
            {
                const int whole = PictureFit::WholeWithin(available, native, dpr);
                if (whole >= 1)
                    picture = QSizeF(PictureFit::LogicalForWhole(native, whole, dpr));
                else
                    picture.scale(QSizeF(available), Qt::KeepAspectRatio);
            }
        }
        const QSize smallest = (minimumSize() - chrome).expandedTo(QSize(1, 1));
        if (picture.width() < smallest.width() || picture.height() < smallest.height())
            picture = QSizeF(PictureFit::LogicalForWhole(native, PictureFit::WholeCovering(smallest, native, dpr), dpr));

        const QSize target = picture.toSize() + chrome;
        if (target == size())
            return;

        _fitTarget = target;
        _fitClock.start();
        resize(target);
    }
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    qDebug() << "QCloseEvent : Closing application";

    // Unsaved media the policy leaves to the user: asked before anything is torn down (Cancel keeps the window)
    if (!confirmUnsavedMedia())
    {
        event->ignore();
        return;
    }

    if (_toolBarManager)
    {
        _toolBarManager->saveSettings();
    }
    if (_statusBarManager)
    {
        _statusBarManager->saveSettings();
    }
    saveViewSettings();

    // ============================================================
    // PHASE 1: NOTIFY ALL WINDOWS/WIDGETS (instant)
    // This must happen FIRST, before ANY cleanup, to block all
    // pending UI refreshes that could crash on inconsistent state
    // ============================================================
    qDebug() << "QCloseEvent : Phase 1 - Notifying all windows/widgets";

    if (debuggerWindow)
    {
        debuggerWindow->prepareForShutdown();  // Propagates to all child widgets
    }
    if (logWindow)
    {
        logWindow->prepareForShutdown();
    }
    if (_screenWrapper)
    {
        _screenWrapper->prepareForShutdown();
    }

    // A ZX-Poly group: stop the master's loop and remove the four instances
    releaseZXPolyGroup();

    // Also notify EmulatorManager to block automation requests
    _emulatorManager->PrepareForShutdown();

    qDebug() << "QCloseEvent : Phase 1 complete - All widgets notified";

    // ============================================================
    // PHASE 2: DEINITIALIZE (existing cleanup code)
    // Now safe to proceed - all UI refreshes are blocked
    // ============================================================
    qDebug() << "QCloseEvent : Phase 2 - Deinitialization";

    // Clean up automation resources
    cleanupAutomation();

    event->accept();

    // Unsubscribe from all message bus events
    unsubscribeFromMessageBus();

    // FIRST: Release the emulator properly (unbinds, clears pointers)
    // This must happen BEFORE windows are destroyed
    if (_emulator)
    {
        releaseEmulator();
    }

    // Then every instance the window does not show (started through WebAPI / MCP / CLI: headless). Left to the
    // manager's destructor they would stop during exit(), after other statics are gone, and their threads crash
    // on destroyed mutexes
    _emulatorManager->ShutdownAllEmulators();

    // Close debugger (now safe - emulator already released)
    if (debuggerWindow)
    {
        _dockingManager->removeDockableWindow(debuggerWindow);
        debuggerWindow->hide();
        delete debuggerWindow;
        debuggerWindow = nullptr;
    }

    // Close LogViewer
    if (logWindow)
    {
        _dockingManager->removeDockableWindow(logWindow);
        logWindow->hide();
        delete logWindow;
        logWindow = nullptr;
    }

    // Close Tape Manager: it is a parentless top-level, so it must be
    // destroyed here or it keeps the application alive after the main
    // window closes (quitOnLastWindowClosed still sees it open)
    if (tapeManagerWindow)
    {
        _dockingManager->removeDockableWindow(tapeManagerWindow);
        tapeManagerWindow->hide();
        delete tapeManagerWindow;
        tapeManagerWindow = nullptr;
    }
    if (mediaPanelWindow)
    {
        _dockingManager->removeDockableWindow(mediaPanelWindow);
        mediaPanelWindow->hide();
        delete mediaPanelWindow;
        mediaPanelWindow = nullptr;
    }
    delete _controllerToast;
    _controllerToast = nullptr;
    delete _streamDeckDialog;
    _streamDeckDialog = nullptr;
    delete _streamDeckSupervision;  // the daemon's lease goes back: it ends unless the studio still holds it
    _streamDeckSupervision = nullptr;
    delete _controllersDialog;
    _controllersDialog = nullptr;
    if (_statusBarManager)
        _statusBarManager->setControllers(nullptr);  // its 200 ms refresh still runs until the event loop ends
    // The handheld UI's input tap: no event reaches the pad any more, a post on its way finds it gone
    if (_handheldPadAlive)
        _handheldPadAlive->store(false);
#ifdef ENABLE_CONTROLLERS
    if (_hostControllers)
        _hostControllers->Service().SetUiTap({});
#endif
    delete _hostControllers;
    _hostControllers = nullptr;
    if (networkWindow)
    {
        _dockingManager->removeDockableWindow(networkWindow);
        networkWindow->hide();
        delete networkWindow;
        networkWindow = nullptr;
    }
    if (trafficWindow)
    {
        _dockingManager->removeDockableWindow(trafficWindow);
        trafficWindow->hide();
        delete trafficWindow;
        trafficWindow = nullptr;
    }
    if (_ft812DebugWindow)
    {
        _dockingManager->removeDockableWindow(_ft812DebugWindow);
        _ft812DebugWindow->hide();
        delete _ft812DebugWindow;
        _ft812DebugWindow = nullptr;
    }

    // Shutdown device screen
    if (_screenWrapper)
    {
        _screenWrapper->detach();
    }

    qDebug() << "QCloseEvent : Emulator shutdown complete";
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    schedulePublishWindowDisplay();  // a hand resize ends the whole scale
    if (_screenWrapper && ui->contentFrame) {
        // fitToParent() sets move+resize atomically, so no deferred
        // re-centering dance is needed anymore
        _screenWrapper->fitToParent();

        // Repaint contentFrame to clear stale pixels from the previous larger rect
        ui->contentFrame->update();
    }

    // Update normal geometry ONLY when in normal state
    // This preserves the geometry for: normal → maximized → fullscreen → maximized → normal
    //
    // IMPORTANT (Windows): resizeEvent can fire BEFORE windowState() updates. This means
    // we might receive a maximized-size geometry while windowState() still returns NoState.
    // Guard against this by checking if the geometry looks like a maximized size.
    if (!(windowState() & Qt::WindowMaximized) && !(windowState() & Qt::WindowFullScreen))
    {
        QRect currentGeom = geometry();
        QScreen* screen = this->screen();
        bool looksLikeMaximized = false;

        if (screen)
        {
            QRect availableGeom = screen->availableGeometry();
            // Check if width and height are suspiciously close to screen size (within 50px tolerance)
            bool widthMatchesScreen = std::abs(currentGeom.width() - availableGeom.width()) < 50;
            bool heightMatchesScreen = std::abs(currentGeom.height() - availableGeom.height()) < 50;
            looksLikeMaximized = widthMatchesScreen && heightMatchesScreen;
        }

        if (!looksLikeMaximized)
        {
            _normalGeometry = currentGeom;

            // A window-system resize we did not ask for is the user dragging the edge
            // (not the window system's own steps towards our size: it animates a resize on some platforms)
            constexpr qint64 kAnimationMs = 1500;
            const bool ours = _fitClock.isValid() && _fitClock.elapsed() < kAnimationMs;
            if (_initialFitDone && event->spontaneous() && !ours && event->size() != _fitTarget)
                _userResizedWindow = true;
        }
    }

    // Notify docked child windows
    _dockingManager->updateDockedWindows();

    QWidget::resizeEvent(event);
}

void MainWindow::moveEvent(QMoveEvent* event)
{
    QWidget::moveEvent(event);

    // Notify docked child windows
    if (_dockingManager)
        _dockingManager->updateDockedWindows();

    // Update normal geometry ONLY when in normal state
    // Same guard as resizeEvent - see comments there for details about Windows race condition
    if (!(windowState() & Qt::WindowMaximized) && !(windowState() & Qt::WindowFullScreen))
    {
        QRect currentGeom = geometry();
        QScreen* screen = this->screen();
        bool looksLikeMaximized = false;

        if (screen)
        {
            QRect availableGeom = screen->availableGeometry();
            bool widthMatchesScreen = std::abs(currentGeom.width() - availableGeom.width()) < 50;
            bool heightMatchesScreen = std::abs(currentGeom.height() - availableGeom.height()) < 50;
            looksLikeMaximized = widthMatchesScreen && heightMatchesScreen;
        }

        if (!looksLikeMaximized)
        {
            _normalGeometry = currentGeom;
        }
    }
}

bool MainWindow::event(QEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // The display's scale changed under the window (Windows' Scale setting, a monitor of another DPI): a whole zoom
    // takes other device pixels, refitted once Qt has the new ratio everywhere
    if (event->type() == QEvent::DevicePixelRatioChange)
        QTimer::singleShot(0, this, [this]() {
            updateScreenMinimumSize();
            refitWindowToPicture();
        });
#endif
    return QMainWindow::event(event);
}

void MainWindow::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::WindowStateChange)
    {
        schedulePublishWindowDisplay();  // full screen / maximized: the automation's copy follows
        QWindowStateChangeEvent* stateEvent = static_cast<QWindowStateChangeEvent*>(event);
        Qt::WindowStates oldState = stateEvent->oldState();
        Qt::WindowStates newState = windowState();

        // Debug output for state transitions
        auto stateToString = [](Qt::WindowStates state) -> QString {
            QStringList states;
            if (state == Qt::WindowNoState)
                states << "NoState";
            if (state & Qt::WindowMinimized)
                states << "Minimized";
            if (state & Qt::WindowMaximized)
                states << "Maximized";
            if (state & Qt::WindowFullScreen)
                states << "FullScreen";
            if (state & Qt::WindowActive)
                states << "Active";
            return states.join(" | ");
        };

        qDebug().noquote() << "Window state changed from:" << stateToString(oldState)
                           << "to:" << stateToString(newState);

#ifdef Q_OS_MAC
        handleWindowStateChangeMacOS(oldState, newState);
#elif defined(Q_OS_WIN)
        handleWindowStateChangeWindows(oldState, newState);
#else
        handleWindowStateChangeLinux(oldState, newState);
#endif

        update();
        event->accept();
    }

    QWidget::changeEvent(event);
}

void MainWindow::handleWindowStateChangeMacOS(Qt::WindowStates oldState, Qt::WindowStates newState)
{
    // Prevent recursive calls
    QScopedValueRollback<bool> guard(_inHandler, true);

    // Handle maximize state (triggered by green button or double-click, or returning from fullscreen)
    if (newState & Qt::WindowMaximized && !(newState & Qt::WindowFullScreen))
    {
        qDebug() << "Maximizing window (macOS)";

        _isFullScreen = false;

        // Restore normal palette if needed
        if (palette() != _originalPalette)
        {
            setPalette(_originalPalette);
        }

        // Show menu bar if hidden
        menuBar()->show();
        _statusBarManager->restoreVisibility();
        _toolBarManager->restoreVisibility();
    }
    // Handle entering fullscreen
    else if (newState & Qt::WindowFullScreen)
    {
        qDebug() << "Entering fullscreen (macOS)";

        _isFullScreen = true;

        // Store previous geometry if we're not already in fullscreen
        if (!(oldState & Qt::WindowFullScreen))
        {
            _normalGeometry = (oldState & Qt::WindowMaximized) ? _normalGeometry : geometry();
            qDebug() << "Stored normal geometry for fullscreen:" << _normalGeometry;
        }

        // Apply fullscreen palette: black background around emulated system screen
        QPalette palette;
        palette.setColor(QPalette::Window, Qt::black);
        setPalette(palette);

        // Hide all control elements
        statusBar()->hide();
        _toolBarManager->hideForFullScreen();

        // Release modifier keys so no modifier key (Cmd/Ctrl/Shift) stays stuck in emulator
        if (_emulator)
        {
            MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
            std::string targetId = _emulator->GetUUID();
            messageCenter.Post(MC_KEY_RELEASED, new KeyboardEvent(ZXKEY_CAPS_SHIFT, KEY_RELEASED, targetId));
            messageCenter.Post(MC_KEY_RELEASED, new KeyboardEvent(ZXKEY_SYM_SHIFT, KEY_RELEASED, targetId));
            KeyboardManager::postHeldKeyReleases(targetId);  // physical keys (PS/2 machines)
            qDebug() << "Released modifier keys (CAPS_SHIFT, SYM_SHIFT) on entering fullscreen";
        }
    }
    // Handle restore to normal state
    else if (!(newState & (Qt::WindowMinimized | Qt::WindowMaximized | Qt::WindowFullScreen)))
    {
        qDebug() << "Restoring to normal state (macOS)";

        _isFullScreen = false;

        // Restore normal styling
        setPalette(_originalPalette);

        // Show controls instantly so the layout calculates the correct target geometry for the OS animation.
        // (Docking manager updates are still deferred in the shortcut handler to prevent stutter).
        menuBar()->show();
        _statusBarManager->restoreVisibility();
        _toolBarManager->restoreVisibility();

        // macOS natively handles returning to the previous geometry after un-maximizing or exiting fullscreen.
        // Calling setGeometry explicitly here breaks the native animation.
    }

    // Ensure the window is properly updated
    activateWindow();
    raise();
}

void MainWindow::handleWindowStateChangeWindows(Qt::WindowStates oldState, Qt::WindowStates newState)
{
    // Track geometry when transitioning TO maximized state (from normal)
    // This ensures _normalGeometry is preserved for the chain: normal → maximized → fullscreen → maximized → normal
    if ((newState & Qt::WindowMaximized) && !(oldState & Qt::WindowMaximized) && !(oldState & Qt::WindowFullScreen))
    {
        // Going from normal to maximized - we need to save normal geometry
        // But geometry() may already be changing, so this is just for logging
        // The actual preservation happens in handleFullScreenShortcutWindows()
        qDebug() << "Maximized state detected (Windows) - _normalGeometry preserved:" << _normalGeometry;
    }

    // Handle ENTERING fullscreen state styling
    if (newState & Qt::WindowFullScreen)
    {
        _isFullScreen = true;
        qDebug() << "FullScreen state detected (Windows)";

        // Apply fullscreen styling
        QPalette palette;
        palette.setColor(QPalette::Window, Qt::black);
        setPalette(palette);
        statusBar()->hide();
        _toolBarManager->hideForFullScreen();
    }

    // Handle EXITING maximized state (restore button clicked)
    // This restores _normalGeometry when going from maximized → normal
    if ((oldState & Qt::WindowMaximized) && !(newState & Qt::WindowMaximized) && !(newState & Qt::WindowFullScreen))
    {
        // Going from maximized to normal - restore saved normal geometry
        if (_normalGeometry.isValid() && !_normalGeometry.isEmpty())
        {
            qDebug() << "Exiting maximized (Windows) - restoring normal geometry:" << _normalGeometry;
            // Use a timer to ensure the window manager has processed the state change
            // IMPORTANT: Use QPointer to guard against object destruction before timer fires
            QRect savedGeom = _normalGeometry;
            QPointer<MainWindow> guard(this);
            const quint64 fitSerial = _windowFitSerial;
            QTimer::singleShot(50, this, [guard, savedGeom, fitSerial]() {
                if (!guard)
                    return;  // Object was destroyed, bail out
                // A window fit since (View > Scale: Windows may report leaving maximized twice) owns the geometry
                if (guard->_windowFitSerial != fitSerial)
                    return;
                if (!(guard->windowState() & Qt::WindowMaximized) && !(guard->windowState() & Qt::WindowFullScreen))
                {
                    qDebug() << "Applying normal geometry after un-maximize:" << savedGeom;
                    guard->setGeometry(savedGeom);
                    guard->applyPendingScale();  // View > Scale left the maximized state: its fit after the restore
                }
            });
        }
    }
    // Note: Exiting fullscreen is handled by handleFullScreenShortcutWindows()
    // Do NOT duplicate that logic here as it would interfere with geometry restoration
}

void MainWindow::handleWindowStateChangeLinux(Qt::WindowStates oldState, Qt::WindowStates newState)
{
    // Handle maximize state
    if (newState & Qt::WindowMaximized && !(newState & Qt::WindowFullScreen))
    {
        qDebug() << "Maximized (Linux)";

        // If coming from fullscreen, restore UI elements
        if (_isFullScreen)
        {
            setPalette(_originalPalette);
            menuBar()->show();
            _statusBarManager->restoreVisibility();
            _toolBarManager->restoreVisibility();
        }

        // Ensure we're not in fullscreen mode
        _isFullScreen = false;

        showMaximized();
    }
    // Handle fullscreen state
    // NOTE: The shortcut handler (handleFullScreenShortcutLinux) already saved geometry and called showFullScreen().
    // We should NOT call hide() or showFullScreen() here - that causes an immediate state change
    // back to NoState, resulting in fullscreen "blinking". Just update styling.
    // NOTE: Geometry is already saved in handleFullScreenShortcutLinux - do NOT re-save here.
    else if (newState & Qt::WindowFullScreen)
    {
        qDebug() << "FullScreen (Linux) - updating styling only";

        _isFullScreen = true;

        // Apply fullscreen styling (but don't touch window state or geometry)
        QPalette palette;
        palette.setColor(QPalette::Window, Qt::black);
        setPalette(palette);
        menuBar()->hide();
        statusBar()->hide();
        _toolBarManager->hideForFullScreen();
    }
    // Handle restore state
    // NOTE: The shortcut handler (handleFullScreenShortcutLinux) already called showNormal()/showMaximized().
    // We should NOT call hide() or showNormal() here - that causes crashes and state conflicts.
    // Just update styling.
    else if (!(newState & (Qt::WindowMinimized | Qt::WindowMaximized | Qt::WindowFullScreen)))
    {
        qDebug() << "Restored (Linux) - updating styling only";

        // Skip intermediate restore events (e.g., unmaximizing when not coming from fullscreen)
        if (oldState & Qt::WindowMaximized && !_isFullScreen)
        {
            return;
        }

        _isFullScreen = false;

        // Restore normal styling (but don't touch window state)
        setPalette(_originalPalette);
        menuBar()->show();
        _statusBarManager->restoreVisibility();
        _toolBarManager->restoreVisibility();

        if (_screenWrapper && ui->contentFrame && _screenWrapper->widget())
        {
            _screenWrapper->fitToParent();
        }
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    // Highlight the drop area: red, with the reason over the screen, when nothing takes the file
    const DropPaths::Result dragged = DropPaths::FromMime(event->mimeData());
    showDropVerdict(dragged.paths.isEmpty() ? QString() : dragged.paths.first(), dragged.refusal);

    // Allow dropping files into window (a refused file is told again, and nothing happens)
    event->acceptProposedAction();
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent* event)
{
    Q_UNUSED(event);
    onDropDragLeft();
}

void MainWindow::dropEvent(QDropEvent* event)
{
    if (event->mimeData()->hasUrls())
    {
        const DropPaths::Result dropped = DropPaths::FromMime(event->mimeData());
        qDebug() << dropped.paths.size() << "files dropped:" << dropped.paths.join(",") << dropped.refusal;
        onFilesDropped(dropped.paths, dropped.refusal);
        return;
    }
    clearDropVerdict();
}

void MainWindow::keyPressEvent(QKeyEvent* event)
{
    event->accept();

    // qDebug() << "MainWindow : keyPressEvent , key : " << event->text();
}

void MainWindow::mousePressEvent(QMouseEvent* event)
{
    event->accept();

    qDebug() << "MainWindow : mousePressEvent";
}
/// endregion </QWidget events override>

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    // Handle main window dragging state for docking manager
    if (watched == this)
    {
        if (event->type() == QEvent::NonClientAreaMouseButtonPress)
        {
            if (_dockingManager)
                _dockingManager->setSnappingLocked(true);
        }
        else if (event->type() == QEvent::NonClientAreaMouseButtonRelease)
        {
            if (_dockingManager)
                _dockingManager->setSnappingLocked(false);
        }
    }

    switch (event->type())
    {
        case QEvent::KeyPress: {
            QKeyEvent* keyEvent = static_cast<QKeyEvent*>(event);
            QString keyName = QKeySequence(keyEvent->key()).toString();
            QString hexScanCode = QString("0x%1").arg(keyEvent->nativeScanCode(), 4, 16, QLatin1Char('0'));
            QString hexVirtualKey = QString("0x%1").arg(keyEvent->nativeVirtualKey(), 4, 16, QLatin1Char('0'));

            // qDebug() << "MainWindow : eventFilter - keyPress, scan: " << hexScanCode << "virt: " << hexVirtualKey
            //          << " key: " << keyName << " " << keyEvent->text();

            /*
            if (keyEvent->key() == Qt::Key_F1)
            {
                   if( QWidget* w = QApplication::widgetAt( QCursor::pos() ) )
                   {
                           if( w == XXX )
                           {
                                  // show help
                                  return;
                            }
                   }
            }
            */

            _screenWrapper->handleExternalKeyPress(keyEvent);
        }
        break;
        case QEvent::KeyRelease: {
            QKeyEvent* keyEvent = static_cast<QKeyEvent*>(event);
            QString keyName = QKeySequence(keyEvent->key()).toString();
            QString hexScanCode = QString("0x%1").arg(keyEvent->nativeScanCode(), 4, 16, QLatin1Char('0'));
            QString hexVirtualKey = QString("0x%1").arg(keyEvent->nativeVirtualKey(), 4, 16, QLatin1Char('0'));

            // qDebug() << "MainWindow : eventFilter - keyRelease, scan: " << hexScanCode << "virt: " << hexVirtualKey
            //          << " key: " << keyName << " " << keyEvent->text();

            _screenWrapper->handleExternalKeyRelease(keyEvent);
        }
        break;
        case QEvent::Move:
            _lastCursorPos = QCursor::pos();
            break;
        case QEvent::Resize:
            if (watched == ui->contentFrame && _screenWrapper && _screenWrapper->widget())
            {
                _screenWrapper->fitToParent();
            }
            if (_dockingManager)
                _dockingManager->updateDockedWindows();
            break;

        case QEvent::NonClientAreaMouseButtonPress:
            _lastCursorPos = QCursor::pos();
            break;
        case QEvent::NonClientAreaMouseButtonRelease:
            _dockingManager->updateDockedWindows();
            break;
        case QEvent::NonClientAreaMouseMove: {
            if (watched == this && static_cast<QMouseEvent*>(event)->buttons() == Qt::LeftButton)
            {
                QPoint currentPos = QCursor::pos();
                QPoint delta = currentPos - _lastCursorPos;
                _dockingManager->moveDockedWindows(delta);

                _lastCursorPos = currentPos;
            }
        }
        break;
        default:
            break;
    }

    // The emulator screen consumes key presses (ShortcutOverride accepted), so the
    // View -> Full Screen shortcut is matched here when it reaches us as a plain key
    // press; when the shortcut map handles it instead, the press never arrives here
    if (event->type() == QEvent::KeyPress && _menuManager)
    {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        QAction* fullScreen = _menuManager->fullScreenAction();
        if (fullScreen && !keyEvent->isAutoRepeat() &&
            QKeySequence(static_cast<int>(keyEvent->modifiers().toInt() | keyEvent->key())) == fullScreen->shortcut())
        {
            fullScreen->trigger();
            return true;
        }
    }

    return QMainWindow::eventFilter(watched, event);
}

// endregion </Protected members>

// region <Slots>

void MainWindow::toggleEmulatorStartStop()
{
    // Smart start/stop toggle (used by the menu Start action and file loading)
    // It handles multiple states:
    // - If emulator is NULL -> Create and start new instance
    // - If emulator is RUNNING or PAUSED -> Stop and destroy instance
    //
    // Note: Menu / toolbar actions use specific handlers (handleStartEmulator, handlePauseEmulator,
    // handleResumeEmulator) that don't have this "smart" behavior - they do exactly what they say.

    // Lock will be removed after method exit
    QMutexLocker ml(&lockMutex);

    if (_emulator == nullptr)
    {

        // Clear log
        logWindow->reset();

        // Create a new emulator instance (use local var - adoptEmulator will set _emulator)
        //
        // The symbolic id is not decoration: it identifies the instance in the
        // manager, in log lines, and it is what TTD stores as emulator_id in a
        // session dump. It used to be "test", which is what every recording made
        // from this app was labelled with.
        // A one-shot request (a file that names its machine) wins over the Machine menu's choice
        const bool oneShot = !_nextEmulatorModel.empty();
        const std::string& startModel = oneShot ? _nextEmulatorModel : _pickedModel;
        const uint32_t startRamKb = oneShot ? _nextEmulatorRamKb : _pickedRamKb;
        auto newEmulator = startModel.empty()
            ? _emulatorManager->CreateEmulator("unreal-qt", LoggerLevel::LogInfo)
            : _emulatorManager->CreateEmulatorWithModelAndRAM("unreal-qt", startModel, startRamKb, LoggerLevel::LogInfo);
        _pickedModel.clear();  // the menu follows the running machine from here
        _pickedRamKb = 128;

        // Initialize emulator instance
        if (newEmulator)
        {
            _lastFrameCount = 0;

            newEmulator->DebugOff();

            /// region <Setup logging>
            // Redirect all module logger output to LogWindow
            if (true)
            {
                ModuleLogger& logger = *newEmulator->GetLogger();
                logger.SetLoggingLevel(LoggerLevel::LogInfo);

                // Mute frequently firing events
                logger.TurnOffLoggingForModule(PlatformModulesEnum::MODULE_Z80,
                                               PlatformZ80SubmodulesEnum::SUBMODULE_Z80_M1);
                logger.TurnOffLoggingForModule(PlatformModulesEnum::MODULE_IO,
                                               PlatformIOSubmodulesEnum::SUBMODULE_IO_GENERIC);
                logger.TurnOffLoggingForModule(PlatformModulesEnum::MODULE_IO,
                                               PlatformIOSubmodulesEnum::SUBMODULE_IO_IN);
                logger.TurnOffLoggingForModule(PlatformModulesEnum::MODULE_IO,
                                               PlatformIOSubmodulesEnum::SUBMODULE_IO_OUT);
                logger.TurnOffLoggingForModule(PlatformModulesEnum::MODULE_MEMORY,
                                               PlatformMemorySubmodulesEnum::SUBMODULE_MEM_ROM);
                logger.TurnOffLoggingForModule(PlatformModulesEnum::MODULE_CORE,
                                               PlatformCoreSubmodulesEnum::SUBMODULE_CORE_MAINLOOP);

                logger.TurnOffLoggingForAll();
                // logger.TurnOnLoggingForModule(MODULE_IO, SUBMODULE_IO_TAPE);
                // logger.TurnOnLoggingForModule(MODULE_IO, SUBMODULE_IO_IN);
                // logger.TurnOnLoggingForModule(MODULE_IO, SUBMODULE_IO_OUT);
                // logger.TurnOnLoggingForModule(MODULE_DISK, SUBMODULE_DISK_FDC);
                logger.TurnOnLoggingForModule(MODULE_CORE, SUBMODULE_CORE_GENERIC);
                logger.TurnOnLoggingForModule(MODULE_LOADER, SUBMODULE_LOADER_SNA);
                logger.TurnOnLoggingForModule(MODULE_LOADER, SUBMODULE_LOADER_Z80);

                std::string dumpSettings = logger.DumpSettings();
                qDebug("%s", dumpSettings.c_str());

                // Mute I/O outs to frequently used ports
                EmulatorContext* newContext = newEmulator->GetContext();
                if (newContext && newContext->pPortDecoder)
                {
                    PortDecoder& portDecoder = *newContext->pPortDecoder;
                    portDecoder.MuteLoggingForPort(0x00FE);
                    portDecoder.MuteLoggingForPort(0x7FFD);
                    portDecoder.MuteLoggingForPort(0xFFFD);
                    portDecoder.MuteLoggingForPort(0xBFFD);
                }

                // NOTE: Disabled debug code that redirects logger output to LogWindow.
                // The pointer-to-member cast triggers MSVC C4407 warning due to multiple inheritance.
                // Uncomment and fix the callback binding if this functionality is needed.
                /*
                if (true)  // Change to true to enable
                {
                    // Redirect all module logger output to the LogWindow
                    ModuleLoggerObserver* loggerObserverInstance = static_cast<ModuleLoggerObserver*>(logWindow);
                    ModuleObserverObserverCallbackMethod loggerCallback =
                        static_cast<ModuleObserverObserverCallbackMethod>(&LogWindow::Out);
                    logger.SetLoggerOut(loggerObserverInstance, loggerCallback);
                    logWindow->reset();
                    logWindow->show();
                }
                */
            }

            /// endregion </Setup logging>

            /// region <Setup breakpoints>
            // BreakpointManager& breakpointManager = *newEmulator->GetBreakpointManager();
            // breakpointManager.AddExecutionBreakpoint(0x05ED);   // LD_SAMPLE in SOS48
            // breakpointManager.AddExecutionBreakpoint(0x05FA);   // LD_SAMPLE - pilot edge detected
            // breakpointManager.AddExecutionBreakpoint(0x0562);   // LD_BYTES - first IN A,($FE)
            // breakpointManager.AddExecutionBreakpoint(0x04D8);   // SA_LEADER - 5 seconds of pilot during SAVE
            /// endregion </Setup breakpoints>

            // Adopt the emulator using central adoption flow
            // This handles: audio, screen, binding, debugger, menu, UI state
            // NOTE: This sets _emulator - do not set it before calling this!
            adoptEmulator(newEmulator, EmulatorOrigin::CreatedByGui);

            // Start in async own thread - use EmulatorManager for lifecycle
            std::string emulatorId = newEmulator->GetId();
            _emulatorManager->StartEmulatorAsync(emulatorId);

            fflush(stdout);
            fflush(stderr);

            // DEBUG: Reset ZX-Spectrum each 2 seconds
            // QTimer *timer = new QTimer(this);
            // connect(timer, SIGNAL(timeout()), this, SLOT(resetEmulator()));
            // timer->start(2000);
        }
        else
        {
            _emulator = nullptr;
        }
    }
    else
    {

        // STOP: Use the central release flow for proper cleanup
        // This ensures m_binding->unbind() is called and all pointers are nullified
        if (_emulator)
        {
            // Stop emulator first (it's still running)
            std::string emulatorId = _emulator->GetId();
            _emulatorManager->StopEmulator(emulatorId);

            // Release using canonical flow (unbinds, clears all pointers, removes from manager)
            releaseEmulator();
        }

        _lastFrameCount = 0;

        fflush(stdout);
        fflush(stderr);
        updateMenuStates();

        // Check if there are other running emulators to adopt
        tryAdoptRemainingEmulator();
    }
}

void MainWindow::handleFullScreenShortcut()
{
    // IMPORTANT: Release modifier keys (Ctrl, Shift) to prevent stuck keys in emulator.
    // The fullscreen shortcut (with its modifier keys) sends a modifier press to the emulator. During
    // window state transitions, the key release may be missed, causing the Ctrl key
    // to stay "stuck" in the emulator's keyboard state.
    if (_emulator)
    {
        MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
        std::string targetId = _emulator->GetUUID();

        // Release CAPS_SHIFT (Ctrl on PC keyboard) - value 0x04 but logs show 0x05
        // ZXKEY_CAPS_SHIFT = 0x04, plus 1 for press/release offset
        messageCenter.Post(MC_KEY_RELEASED, new KeyboardEvent(ZXKEY_CAPS_SHIFT, KEY_RELEASED, targetId));

        // Release SYM_SHIFT (Shift on PC keyboard) as well
        messageCenter.Post(MC_KEY_RELEASED, new KeyboardEvent(ZXKEY_SYM_SHIFT, KEY_RELEASED, targetId));
        KeyboardManager::postHeldKeyReleases(targetId);  // physical keys (PS/2 machines)

        qDebug() << "Released modifier keys (CAPS_SHIFT, SYM_SHIFT) before fullscreen toggle";
    }

#ifdef Q_OS_WIN
    handleFullScreenShortcutWindows();
#elif defined(Q_OS_MAC)
    handleFullScreenShortcutMacOS();
#elif defined(Q_OS_LINUX)
    handleFullScreenShortcutLinux();
#endif
}

void MainWindow::handleFullScreenShortcutWindows()
{
    if (isFullScreen())
    {
        // ========== EXITING FULLSCREEN ==========
        qDebug() << "Exiting fullscreen (Windows)";
        _isFullScreen = false;

        // Restore UI elements
        setPalette(_originalPalette);
        setWindowFlags(windowFlags() & ~Qt::FramelessWindowHint);
        menuBar()->show();
        _statusBarManager->restoreVisibility();
        _toolBarManager->restoreVisibility();

        // Restore window state
        if (_preFullScreenState & Qt::WindowMaximized)
        {
            // If window was maximized before fullscreen, restore to maximized
            qDebug() << "Restoring to maximized state";
            showMaximized();
        }
        else
        {
            // Capture geometry by VALUE - it may be overwritten before timer fires
            QRect savedGeom = _normalGeometry;
            qDebug() << "Restoring to normal state with geometry:" << savedGeom;
            showNormal();

            // Wait for window manager to process the state change, then restore geometry
            // IMPORTANT: Use QPointer to guard against object destruction before timer fires
            QPointer<MainWindow> guard(this);
            const quint64 fitSerial = _windowFitSerial;
            QTimer::singleShot(100, this, [guard, savedGeom, fitSerial]() {
                if (!guard)
                    return;  // Object was destroyed, bail out
                if (guard->_windowFitSerial != fitSerial)  // a window fit since owns the geometry
                    return;
                qDebug() << "Applying saved geometry:" << savedGeom;
                guard->setGeometry(savedGeom);
                guard->applyPendingScale();  // View > Scale left full screen: its fit after the restore
            });
        }

        if (_dockingManager)
        {
            _dockingManager->onExitFullscreen();
            // Delay unlocking snapping to allow window state to settle
            QPointer<MainWindow> guard(this);
            QTimer::singleShot(200, this, [guard]() {
                if (!guard)
                    return;
                if (guard->_dockingManager)
                    guard->_dockingManager->setSnappingLocked(false);
            });
        }

        // Restore focus to main window and device screen for keyboard input
        // DockingManager now uses WA_ShowWithoutActivating so it won't steal focus
        activateWindow();
        raise();
        if (_screenWrapper)
        {
            _screenWrapper->widget()->setFocus();
            qDebug() << "Focus restored to _screenWrapper after exiting fullscreen";
        }
    }
    else
    {
        // ========== ENTERING FULLSCREEN ==========
        // CRITICAL: Save geometry properly based on current state
        // This supports the full chain: normal → maximized → fullscreen → maximized → normal
        _preFullScreenState = (windowState() & Qt::WindowMaximized) ? Qt::WindowMaximized : Qt::WindowNoState;

        if (_preFullScreenState & Qt::WindowMaximized)
        {
            // Entering from MAXIMIZED state - save maximized geometry, preserve normal geometry
            _maximizedGeometry = geometry();
            qDebug() << "Entering fullscreen (Windows) from MAXIMIZED - saved maximized geometry:" << _maximizedGeometry
                     << "preserving normal geometry:" << _normalGeometry;
        }
        else
        {
            // Entering from NORMAL state - save normal geometry
            _normalGeometry = geometry();
            qDebug() << "Entering fullscreen (Windows) from NORMAL - saved geometry:" << _normalGeometry;
        }

        _isFullScreen = true;

        if (_dockingManager)
        {
            _dockingManager->setSnappingLocked(true);
            _dockingManager->onEnterFullscreen();
        }

        QPalette palette;
        palette.setColor(QPalette::Window, Qt::black);
        setPalette(palette);
        menuBar()->hide();
        statusBar()->hide();
        _toolBarManager->hideForFullScreen();

        setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
        showFullScreen();

        // IMPORTANT: Use QPointer to guard against object destruction before timer fires
        QPointer<MainWindow> guard(this);
        QTimer::singleShot(100, this, [guard]() {
            if (!guard)
                return;  // Object was destroyed, bail out
            if (guard->_dockingManager)
                guard->_dockingManager->setSnappingLocked(false);
        });

        // Set focus to device screen for keyboard input
        if (_screenWrapper)
        {
            _screenWrapper->widget()->setFocus();
            qDebug() << "Focus set to _screenWrapper after entering fullscreen";
        }
    }
}

void MainWindow::handleFullScreenShortcutMacOS()
{
    if (windowState() & Qt::WindowFullScreen)
    {
        if (_dockingManager)
            _dockingManager->setSnappingLocked(true);

        // Do NOT use setWindowFlags(Qt::Window) here, as it forces window recreation and kills the native macOS smooth animation.
        // Let macOS natively handle returning to the previous geometry via showMaximized() / showNormal().
        if (_preFullScreenState & Qt::WindowMaximized)
        {
            showMaximized();
        }
        else
        {
            showNormal();
        }

        // Defer child window restoration and unlock until the macOS native swipe animation has fully completed (~400-500ms).
        // Executing heavy docking calculations mid-swipe causes severe choppiness.
        QTimer::singleShot(1000, this, [this]() {
            if (_dockingManager)
            {
                _dockingManager->onExitFullscreen();

                QTimer::singleShot(100, this, [this]() {
                    if (_dockingManager)
                        _dockingManager->setSnappingLocked(false);
                });
            }
        });
    }
    else
    {
        if (_dockingManager)
            _dockingManager->setSnappingLocked(true);
        if (_dockingManager)
            _dockingManager->onEnterFullscreen();

        // Store state and geometry before entering fullscreen
        if (windowState() & Qt::WindowMaximized)
        {
            _preFullScreenState = Qt::WindowMaximized;
            _maximizedGeometry = geometry();
        }
        else
        {
            _preFullScreenState = Qt::WindowNoState;
            _normalGeometry = geometry();
        }
        showFullScreen();
        QTimer::singleShot(100, this, [this]() {
            if (_dockingManager)
                _dockingManager->setSnappingLocked(false);
        });
    }
}

// ============================================================================
// Linux Fullscreen Handler - Simplified Geometry Management
// ============================================================================
//
// CRITICAL: Coordinate System Consistency
// ----------------------------------------
// This implementation uses geometry() exclusively for both saving and restoring
// window position/size. This is ESSENTIAL to prevent drift.
//
// Qt has two coordinate systems:
//   - CLIENT coordinates: The drawable area INSIDE the window frame
//     -> geometry() returns this (excludes title bar, borders)
//     -> setGeometry() expects this
//
//   - FRAME coordinates: The entire window INCLUDING decorations
//     -> frameGeometry() returns this
//     -> pos() returns frame position
//
// THE PROBLEM WE SOLVED:
// Using pos() with setGeometry() mixes coordinate systems:
//   pos()          -> Returns FRAME position (includes title bar)
//   setGeometry()  -> Interprets as CLIENT position (excludes title bar)
//   Result: Window shifts UP by title bar height (~37px) on each toggle
//
// THE SOLUTION:
// Use geometry() for both save and restore - stays entirely in client coords:
//   _savedGeometry = geometry()    -> Save CLIENT geometry
//   setGeometry(_savedGeometry)    -> Restore CLIENT geometry
//   Result: Perfect restoration with no coordinate system mismatch
//
// Flow Overview:
// --------------
// Enter Fullscreen:  Save geometry() → Lock docking → showFullScreen()
// Exit Fullscreen:   Restore UI → showNormal() → Wait 100ms → setGeometry()
//                    → Wait 50ms → Verify (re-apply if drift detected)
//
// Timing is critical on Linux due to window manager asynchronous processing.
// ============================================================================

void MainWindow::handleFullScreenShortcutLinux()
{
    if (isFullScreen())
    {
        // ========== EXITING FULLSCREEN ==========
        qDebug() << "Exiting fullscreen...";

        // Restore UI elements
        _isFullScreen = false;
        setPalette(_originalPalette);
        menuBar()->show();
        _statusBarManager->restoreVisibility();
        _toolBarManager->restoreVisibility();

        // Step 2: Restore window state
        if (_preFullScreenState & Qt::WindowMaximized)
        {
            // If window was maximized before fullscreen, just restore to maximized
            // No geometry restoration needed - window manager handles maximized geometry
            qDebug() << "Restoring to maximized state";
            showMaximized();
        }
        else
        {
            qDebug() << "Restoring to normal state with geometry:" << _normalGeometry;
            showNormal();

            // Wait for window manager to process the state change, then restore geometry
            QTimer::singleShot(100, this, [this]() {
                qDebug() << "Applying saved geometry:" << _normalGeometry;
                setGeometry(_normalGeometry);

                // Verify restoration after another brief delay
                QTimer::singleShot(50, this, [this]() {
                    QRect actualGeometry = geometry();
                    qDebug() << "Verification - actual geometry:" << actualGeometry << "expected:" << _normalGeometry;

                    if (actualGeometry != _normalGeometry)
                    {
                        qDebug() << "Geometry drift detected! Re-applying...";
                        setGeometry(_normalGeometry);
                    }
                    applyPendingScale();  // View > Scale left full screen: its fit after the restore
                });
            });
        }

        // Step 5: Unlock docking after restoration completes
        if (_dockingManager)
        {
            _dockingManager->onExitFullscreen();
            QTimer::singleShot(200, this, [this]() {
                if (_dockingManager)
                    _dockingManager->setSnappingLocked(false);

                // Restore focus to main window and device screen for keyboard input
                // This is needed on Linux where showing docked windows can shift focus
                // (DockingManager uses WA_ShowWithoutActivating but WM may still shift focus)
                activateWindow();
                raise();
                if (_screenWrapper)
                {
                    _screenWrapper->widget()->setFocus();
                    qDebug() << "Focus restored to _screenWrapper after exiting fullscreen (Linux)";
                }
            });
        }
    }
    else
    {
        // ========== ENTERING FULLSCREEN ==========
        qDebug() << "Entering fullscreen...";

        // Save current state and geometry
        _preFullScreenState = (windowState() & Qt::WindowMaximized) ? Qt::WindowMaximized : Qt::WindowNoState;
        _normalGeometry = geometry();  // Client geometry - matches what setGeometry() expects

        qDebug() << "Saved state - maximized:" << (_preFullScreenState & Qt::WindowMaximized)
                 << "geometry:" << _normalGeometry;

        // Lock docking and enter fullscreen
        if (_dockingManager)
        {
            _dockingManager->setSnappingLocked(true);
            _dockingManager->onEnterFullscreen();
        }

        showFullScreen();

        // Step 4: Unlock docking and restore focus after transition
        QTimer::singleShot(100, this, [this]() {
            if (_dockingManager)
                _dockingManager->setSnappingLocked(false);

            // Ensure keyboard focus for the fullscreen shortcut to work
            activateWindow();
            raise();
            if (_screenWrapper)
                _screenWrapper->widget()->setFocus();
        });
    }
}

void MainWindow::handleMessageScreenRefresh(int /*id*/, Message* message)
{
    // NC_VIDEO_FRAME_REFRESH is now a PER-INSTANCE event carrying emulator ID.
    // We only process frames from OUR adopted emulator, ignoring frames from
    // other headless emulators that may be running concurrently.

    if (!_screenWrapper || !_emulator || !message || !message->obj)
    {
        return;
    }

    // Extract emulator ID and frame counter from payload
    EmulatorFramePayload* payload = dynamic_cast<EmulatorFramePayload*>(message->obj);
    if (!payload)
    {
        return;
    }

    // Filter: Only process frames from our adopted emulator
    if (payload->_emulatorId != _emulator->GetUUID())
    {
        // This frame is from a different emulator instance - ignore it
        return;
    }

    // Frame is from our emulator - process it
    uint32_t frameCount = payload->_frameCounter;

    // Invoke screen refresh in main thread
    QMetaObject::invokeMethod(_screenWrapper, [this]() {
        _screenWrapper->refresh();
    }, Qt::QueuedConnection);

    if (_statusBarManager)
    {
        _statusBarManager->notifyFrameRendered(frameCount);  // Atomic; feeds the FPS readout
    }

    // Every frame is computed regardless of mode; a gap in the refresh sequence means
    // rendered frames were not presented. In turbo mode only every Nth frame is rendered
    // by design (MainLoop TURBO_RENDER_DECIMATION), so gaps are expected and not reported.
    // Reported through the module logger (Video/Generic, debug level), never directly to stdout.
    if (frameCount - _lastFrameCount > 1 && !_emulator->IsTurboMode())
    {
        ModuleLogger* logger = _emulator->GetLogger();
        if (logger && logger->GetLevel() <= LoggerLevel::LogDebug &&
            logger->IsLoggingEnabledForLogLevel(PlatformModulesEnum::MODULE_VIDEO,
                                                PlatformVideoSubmodulesEnum::SUBMODULE_VIDEO_GENERIC,
                                                LoggerLevel::LogDebug))
        {
            logger->Debug(PlatformModulesEnum::MODULE_VIDEO, PlatformVideoSubmodulesEnum::SUBMODULE_VIDEO_GENERIC,
                          "Frame refresh gap: rendered frames %u..%u were not presented", _lastFrameCount + 1,
                          frameCount - 1);
        }
    }

    _lastFrameCount = frameCount;
}

void MainWindow::handleSystemReset(int id, Message* message)
{
    // NC_SYSTEM_RESET: a reset may have read another ROM (the Sprinter's BIOS chosen at runtime) and with it made
    // other symbol bundles; the ones the user switched off stay off. The notification names no instance: the window's
    // own is checked on the GUI thread, which owns _emulator
    (void)id;
    (void)message;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (_emulator && _emulatorOrigin == EmulatorOrigin::CreatedByGui && _emulator->GetDebugManager())
                SymbolBundlePreferences::ApplySaved(_emulator->GetDebugManager()->GetLabelManager());
        },
        Qt::QueuedConnection);
}

void MainWindow::handleMediaChangesState(int id, Message* message)
{
    // NC_MEDIA_DIRTY / CLEAN / EJECTED / INSERTED arrive on the MessageCenter dispatch thread: the payload names its
    // emulator, and only this window's one moves the mark. It is set on the GUI thread, which owns _emulator, from the
    // manager's own state
    (void)id;
    auto* payload = message ? dynamic_cast<MediaSlotPayload*>(message->obj) : nullptr;
    if (!payload)
        return;
    const unreal::UUID emulatorId = payload->emulatorId;
    QMetaObject::invokeMethod(
        this,
        [this, emulatorId]() {
            if (_emulator && _emulator->GetUUID() == emulatorId)
                updateUnsavedMediaMark();
        },
        Qt::QueuedConnection);
}

void MainWindow::updateUnsavedMediaMark()
{
    EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;
    setWindowModified(context && context->pMediaManager && !context->pMediaManager->Unsaved().empty());
}

bool MainWindow::confirmUnsavedMedia()
{
    EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;
    if (!context || !context->pMediaManager || _unattendedClose)
        return true;
    const ClosePrompt prompt = ClosePromptFor(context->pMediaManager->Unsaved());
    if (!prompt.ask)
        return true;  // the policy saves (or drops) every one of them as the emulator goes

    QStringList lines;
    for (const UnsavedMediumLine& m : prompt.media)
        lines << QString("%1: %2 (%3) - %4")
                     .arg(QString::fromStdString(m.slot), QString::fromStdString(m.source),
                          QString::fromStdString(m.changes), QString::fromStdString(m.fate));
    QMessageBox box(QMessageBox::Warning, tr("Unsaved Media"),
                    tr("These media have unsaved changes:\n\n%1").arg(lines.join("\n")), QMessageBox::NoButton, this);
    QPushButton* save = box.addButton(tr("Save..."), QMessageBox::AcceptRole);
    QPushButton* drop = box.addButton(tr("Close Without Saving"), QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(save);
    box.exec();

    MediaControl control(context);
    auto run = [&control](const std::string& verb, const std::string& slot, const std::string& path,
                          const std::map<std::string, std::string>& options) {
        return control.Execute(MediaRequest{verb, slot, path, options}).ToValue();
    };
    if (box.clickedButton() == drop)
    {
        // The core would keep an ask composite's changes as a delta: the user said no
        for (const UnsavedMediumLine& m : prompt.media)
            if (m.onRelease == "ask")
                run("discard", m.slot, {}, {});
        return true;
    }
    if (box.clickedButton() != save)
        return false;

    QStringList failed;
    for (const UnsavedMediumLine& m : prompt.media)
    {
        if (!m.asks)
            continue;
        if (m.onRelease == "ask")
        {
            // The strategy dialog of the media panel (S1-S4, writes.save preselected)
            const std::string slot = m.slot;
            FlattenDialog dialog(
                slot,
                [&run, slot](const std::string& verb, const std::string& path, const std::map<std::string, std::string>& options) {
                    return run(verb, slot, path, options);
                },
                _lastDirectory, this);
            if (dialog.exec() != QDialog::Accepted)
                return false;
            continue;
        }
        const MediaReply saved = control.Execute(MediaRequest{"save", m.slot, {}, {}});
        if (!saved.result.Ok())
            failed << QString("%1: %2").arg(QString::fromStdString(m.slot), QString::fromStdString(saved.result.message));
    }
    if (failed.isEmpty())
        return true;
    return QMessageBox::question(this, tr("Unsaved Media"),
                                 tr("These media could not be saved (export them from the Media panel):\n\n%1\n\n"
                                    "Close anyway? Their changes will be lost.")
                                     .arg(failed.join("\n")),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

void MainWindow::handleVideoModeChanged(int id, Message* message)
{
    // NC_VIDEO_MODE_CHANGED: the emulator's framebuffer geometry (and, for
    // size-changing switches, the buffer address) changed - either by the UI
    // overscan toggle or by GUEST SOFTWARE programming an AlCo/Profi/ATM mode
    // via ports. Re-attach the device screen to the new descriptor on the GUI
    // thread (the notification arrives on the MessageCenter dispatch thread).
    (void)id;

    if (!_screenWrapper || !_emulator || !message || !message->obj)
        return;

    EmulatorFramePayload* payload = dynamic_cast<EmulatorFramePayload*>(message->obj);
    if (!payload || payload->_emulatorId != _emulator->GetUUID())
        return;

    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (!_screenWrapper || !_emulator)
                return;
            auto* context = _emulator->GetContext();
            if (!context || !context->pScreen)
                return;

            // A ZX-Poly master is shown through its group's display frame
            if (attachScreenToZXPolyDisplay())
                return;

            auto& fb = context->pScreen->GetFramebufferDescriptor();
            _screenWrapper->init(fb, *context->pScreen);

            // init() -> detach() clears the tear-free frame source - re-install
            Screen* screen = context->pScreen;
            _screenWrapper->setFrameSource(frameSourceFor(screen, context));
        },
        Qt::QueuedConnection);
}

void MainWindow::handleFileOpenRequest(int /*id*/, Message* message)
{
    if (!_emulator)
    {
        qDebug() << "File open request received but no emulator is running";
        return;
    }

    // Check if a filepath was provided in the message payload
    if (message && message->obj)
    {
        // The message payload should be a SimpleTextPayload containing the filepath
        SimpleTextPayload* payload = static_cast<SimpleTextPayload*>(message->obj);
        QString filepath = QString::fromStdString(payload->_payloadText);

        // Use Qt's signal/slot mechanism to handle the file opening on the main thread
        QMetaObject::invokeMethod(this, "openSpecificFile", Qt::QueuedConnection, Q_ARG(QString, filepath));
    }
    else
    {
        // No filepath provided, show a file open dialog on the main thread
        QMetaObject::invokeMethod(this, "openFileDialog", Qt::QueuedConnection);
    }
}

void MainWindow::openSpecificFile(const QString& filepath)
{
    QFileInfo fileInfo(filepath);
    if (fileInfo.exists() && fileInfo.isFile())
    {
        loadFile(filepath, false, LoadOrigin::Unattended);  // the CLI's open: nobody at the window to ask
    }
    else
    {
        qDebug() << "File does not exist or is not a regular file:" << filepath;
        openFileDialog();
    }
}

void MainWindow::openFileDialog()
{
    QStringList snapshotExts = toQStringList(Emulator::SupportedSnapshotExtensions());
    QStringList tapeExts = toQStringList(Emulator::SupportedTapeExtensions());
    QStringList diskExts = toQStringList(Emulator::SupportedDiskExtensions());
    // CD, hard-disk and card images: the machine's CD-ROM drive, IDE units and SD slots
    QStringList storageExts = toQStringList(MediaFormatRegistry::Extensions(MediaKind::Optical)) +
                              toQStringList(MediaFormatRegistry::Extensions(MediaKind::Block));
    storageExts.removeDuplicates();
    QStringList allExts = snapshotExts + tapeExts + diskExts + storageExts;
    allExts.removeDuplicates();

    QString filter = buildFilterGroup(tr("All Supported Files"), allExts) + ";;" +
                     buildFilterGroup(tr("Snapshots"), snapshotExts) + ";;" +
                     buildFilterGroup(tr("Tapes"), tapeExts) + ";;" +
                     buildFilterGroup(tr("Disks"), diskExts) + ";;" +
                     buildFilterGroup(tr("CD, Hard Disk and Card Images"), storageExts) + ";;" +
                     tr("All Files (*)");

    QString filePath = QFileDialog::getOpenFileName(this, tr("Open File"), _lastDirectory, filter);

    if (!filePath.isEmpty())
    {
        loadFile(filePath);
    }
}

void MainWindow::openSnapshotDialog()
{
    QStringList exts = toQStringList(Emulator::SupportedSnapshotExtensions());
    QString filter = buildFilterGroup(tr("Snapshot Files"), exts) + ";;" +
                     buildFilterGroup(tr("SNA Snapshots"), {"sna"}) + ";;" +
                     buildFilterGroup(tr("Z80 Snapshots"), {"z80"}) + ";;" +
                     buildFilterGroup(tr("SZX Snapshots"), {"szx"}) + ";;" +
                     buildFilterGroup(tr("SPG Programs (TS-Conf)"), {"spg"}) + ";;" +
                     buildFilterGroup(tr("NEX Programs (ZX Spectrum Next)"), {"nex"}) + ";;" +
                     buildFilterGroup(tr("SNX Snapshots (NextZXOS)"), {"snx"}) + ";;" +
                     buildFilterGroup(tr("RZX Recordings"), {"rzx"}) + ";;" +
                     tr("All Files (*)");

    QString filePath = QFileDialog::getOpenFileName(this, tr("Open Snapshot"), _lastDirectory, filter);

    if (!filePath.isEmpty())
    {
        loadFile(filePath);
    }
}

void MainWindow::openZXPolyDialog()
{
    QString filter = tr("ZX-Poly (*.zxp *.prom *.trd *.scl)") + ";;" + tr("All Files (*)");
    QString filePath = QFileDialog::getOpenFileName(this, tr("Open ZX-Poly"), _lastDirectory, filter);

    if (!filePath.isEmpty())
    {
        startZXPoly(filePath);
    }
}

void MainWindow::releaseZXPolyGroup()
{
    // A ZX-Poly machine goes as a whole: removing its master (EmulatorManager)
    // unhooks the group and removes the three slaves with it
    if (!_emulator)
        return;
    ZXPolyGroup* group = _emulatorManager->GetZXPolyGroup(_emulator->GetId());
    if (group && group->GetMaster() == _emulator)
        releaseEmulator();
}

void MainWindow::openFromCommandLine(const QString& filePath, const QString& zxpolyModel)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    const bool isZXPolyFile = suffix == QStringLiteral("zxp") || suffix == QStringLiteral("prom");
    if (isZXPolyFile || !zxpolyModel.isEmpty())
        startZXPoly(filePath, zxpolyModel);
    else
        loadFile(filePath, false, LoadOrigin::Unattended);
}

bool MainWindow::attachScreenToZXPolyDisplay()
{
    // The ZX-Poly master's window shows the group's double-resolution display
    // frame (mode 5 is 512 x 384) instead of the master's own framebuffer
    if (!_screenWrapper || !_emulator)
        return false;
    ZXPolyGroup* group = _emulatorManager->GetZXPolyGroup(_emulator->GetId());
    if (!group || group->GetMaster() != _emulator)
        return false;

    _screenWrapper->init(static_cast<uint16_t>(group->GetDisplayWidth()),
                         static_cast<uint16_t>(group->GetDisplayHeight()),
                         const_cast<uint32_t*>(group->GetDisplayBuffer()));
    _screenWrapper->clearDisplayViewport();
    // The group composes its display from its machines' frames on request: no serials, no times
    _screenWrapper->setFrameSource([group](int64_t, uint8_t* dst, size_t dstSize, PresentFrameInfo* info) {
        if (info)
            *info = PresentFrameInfo{};
        return group->CopyDisplay(dst, dstSize);
    });
    return true;
}

ScreenFrames MainWindow::frameSourceFor(Screen* screen, EmulatorContext* context)
{
    // View > Video Synchronization: an instance the window starts showing takes the window's choice (later changes,
    // the automation's included, stay for that instance). The callers pass the shown instance's context
    if (_videoSync && context && _emulator && _videoSyncApplied != _emulator->GetId())
    {
        _videoSyncApplied = _emulator->GetId();
        ApplyVideoSync(context->config, *_videoSync);
    }
    if (_menuManager && context)
        _menuManager->setVideoSyncChecked(context->config.smoothMotion == static_cast<uint8_t>(smoothmotion::Mode::Auto));
    return TimedFrameSource(screen, context);
}

void MainWindow::refreshFrameSource()
{
    if (!_screenWrapper || !_emulator)
        return;
    EmulatorContext* context = _emulator->GetContext();  // lifetime-ok: held by _emulator
    if (!context || !context->pScreen)
        return;
    if (ZXPolyGroup* group = _emulatorManager->GetZXPolyGroup(_emulator->GetId()); group && group->GetMaster() == _emulator)
        return;
    _screenWrapper->setFrameSource(frameSourceFor(context->pScreen, context));
}

void MainWindow::applyGameVideo()
{
    if (!_screenWrapper)
        return;
#ifdef ENABLE_CONTROLLERS
    const controllers::ResolvedProfiles& resolved = _hostControllers->Resolved();
    controllers::VideoProfile video;
    std::string error;
    if (resolved.video.IsNull() || !controllers::ParseVideoProfile(resolved.video, video, error))
    {
        if (!error.empty())
            qWarning("video: %s: %s", resolved.videoProfile.c_str(), error.c_str());
        _screenWrapper->setGameVideo(nullptr);
        return;
    }
    if (EmulatorContext* context = _hostControllers->BoundContext(); context && context->pScreen)
    {
        const FramebufferDescriptor& fb = context->pScreen->GetFramebufferDescriptor();
        if (!controllers::VideoProfileFits(video, fb.width, fb.height, error))
        {
            qWarning("video: %s: %s", resolved.videoProfile.c_str(), error.c_str());
            _screenWrapper->setGameVideo(nullptr);
            return;
        }
    }
    smoothmotion::GameVideo game;
    game.picturePeriod = static_cast<int>(video.picturePeriod);
    game.mode = video.smooth;
    const auto rect = [](const controllers::VideoProfile::Rect& r) { return smoothmotion::Rect{r[0], r[1], r[2], r[3]}; };
    game.window = rect(video.window);
    for (const controllers::VideoProfile::Rect& r : video.exclude)
        game.exclude.push_back(rect(r));
    qInfo("video: %s: picture every %d frames, %s", resolved.videoProfile.c_str(), game.picturePeriod,
          smoothmotion::GameModeName(game.mode));
    _screenWrapper->setGameVideo(&game);
#else
    _screenWrapper->setGameVideo(nullptr);
#endif
}

void MainWindow::startZXPoly(const QString& filePath, const QString& requestedModel)
{
    // Every module of the four is the same stock model: pick a configuration.
    // An edition (.zxp, .prom, multiloader disk) needs a 128K-class one
    QString model = requestedModel;
    if (model.isEmpty())
    {
        QStringList titles;
        QStringList names;
        for (const ZXPolyGroup::Configuration& configuration : ZXPolyGroup::Configurations())
        {
            if (!filePath.isEmpty() && std::string(configuration.baseModel) == "48K")
                continue;
            titles << QString::fromUtf8(configuration.title);
            names << QString::fromUtf8(configuration.name);
        }
        const int pentagon = static_cast<int>(names.indexOf(QStringLiteral("ZXPOLY-PENTAGON")));
        bool accepted = false;
        const QString title = QInputDialog::getItem(this, tr("ZX-Poly"), tr("Machine configuration:"), titles,
                                                    pentagon >= 0 ? pentagon : 0, false, &accepted);
        if (!accepted)
            return;
        model = names.value(titles.indexOf(title));
    }

    QApplication::processEvents();
    _switchingModel = true;

    // Release whatever runs now (a previous ZX-Poly group or a single machine)
    releaseZXPolyGroup();
    if (_emulator)
    {
        if (_emulator->IsRunning())
            _emulator->Stop();  // parks and joins the emulation thread itself
        releaseEmulator();
    }

    std::string error;
    std::shared_ptr<Emulator> master =
        _emulatorManager->CreateZXPolyMachine("", model.toStdString(), filePath.toStdString(), &error);
    if (!master)
    {
        _switchingModel = false;
        const QString reason = QString::fromStdString(error);
        QMessageBox::critical(this, tr("ZX-Poly"),
                              filePath.isEmpty() ? tr("Cannot start ZX-Poly %1:\n%2").arg(model, reason)
                                                 : tr("Cannot start ZX-Poly from %1:\n%2").arg(filePath, reason));
        if (_menuManager)
            _menuManager->updateMachineModelSelection(_emulator);
        return;
    }

    adoptEmulator(master, EmulatorOrigin::CreatedByGui);
    attachScreenToZXPolyDisplay();
    master->StartAsync();

    if (!filePath.isEmpty())
        _lastDirectory = QFileInfo(filePath).absolutePath();
    _switchingModel = false;

    qInfo() << "MainWindow::startZXPoly() - ZX-Poly running from" << filePath << "on" << model;
}

void MainWindow::handleZXPolyConfigurationRequested(const QString& configurationName)
{
    const ZXPolyGroup::Configuration* configuration = ZXPolyGroup::FindConfiguration(configurationName.toStdString());
    if (configuration == nullptr)
        return;

    const QString title = QString::fromUtf8(configuration->title);
    const QMessageBox::StandardButton reply = QMessageBox::question(
        this, tr("Switch Machine Model"),
        tr("Switch to %1?\n\nThis will stop and destroy the current emulator instance.\nAny unsaved state will be lost.")
            .arg(title),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (reply != QMessageBox::Yes || !confirmUnsavedMedia())
    {
        if (_menuManager)
            _menuManager->updateMachineModelSelection(_emulator);
        return;
    }

    // The bare machine: the master runs its ROM, the slaves wait
    startZXPoly(QString(), configurationName);
}

void MainWindow::openTapeDialog()
{
    QStringList exts = toQStringList(Emulator::SupportedTapeExtensions());
    QString filter = buildFilterGroup(tr("Tape Files"), exts) + ";;" +
                     buildFilterGroup(tr("TAP Tapes"), {"tap"}) + ";;" +
                     buildFilterGroup(tr("TZX Tapes"), {"tzx"}) + ";;" +
                     tr("All Files (*)");

    QString filePath = QFileDialog::getOpenFileName(this, tr("Open Tape"), _lastDirectory, filter);

    if (!filePath.isEmpty())
    {
        loadFile(filePath);
    }
}

void MainWindow::openDiskDialog()
{
    QStringList exts = toQStringList(Emulator::SupportedDiskExtensions());
    QString filter = buildFilterGroup(tr("Disk Images"), exts) + ";;" +
                     buildFilterGroup(tr("TRD Images"), {"trd"}) + ";;" +
                     buildFilterGroup(tr("SCL Images"), {"scl"}) + ";;" +
                     buildFilterGroup(tr("FDI Images"), {"fdi"}) + ";;" +
                     buildFilterGroup(tr("UDI Images"), {"udi"}) + ";;" +
                     buildFilterGroup(tr("DSK Images"), {"dsk"}) + ";;" +
                     buildFilterGroup(tr("TD0 Images"), {"td0"}) + ";;" +
                     buildFilterGroup(tr("MGT Images"), {"mgt", "img"}) + ";;" +
                     buildFilterGroup(tr("Raw PC Floppy Images"), {"img", "ima"}) + ";;" +
                     buildFilterGroup(tr("MB-02 Images"), {"mb2", "mbd"}) + ";;" +
                     buildFilterGroup(tr("MDOS (Didaktik) Images"), {"d40", "d80"}) + ";;" +
                     buildFilterGroup(tr("Profi CP/M Images"), {"pro"}) + ";;" +
                     tr("All Files (*)");

    QString filePath = QFileDialog::getOpenFileName(this, tr("Open Disk"), _lastDirectory, filter);

    if (!filePath.isEmpty())
    {
        loadFile(filePath);
    }
}

void MainWindow::loadFile(const QString& filePath, bool mountOnly, LoadOrigin origin)
{
    // Save directory to settings
    saveLastDirectory(filePath);

    // A ZX-Poly snapshot or ROM image is a four-machine group, not a file for this one
    const QString zxpolySuffix = QFileInfo(filePath).suffix().toLower();
    if (zxpolySuffix == QStringLiteral("zxp") || zxpolySuffix == QStringLiteral("prom"))
    {
        startZXPoly(filePath);
        return;
    }

    // A medium goes where the core's analysis says (media-drop-targets design §4):
    // the file's content decides its kind, the machine's slots the targets
    const FileClass fileClass = MediaTargets::Classify(filePath.toStdString());
    if (fileClass.kinds.empty())
    {
        refuseFile(filePath, QString::fromStdString(MediaTargets::Plan(nullptr, fileClass).refusal), origin);
        return;
    }
    if (MediaTargets::IsMedium(fileClass.kinds.front()))
    {
        placeMedium(filePath, fileClass, mountOnly, origin);
        return;
    }

    // Snapshots, recordings, labels, ROM images: by extension
    QString filePathCopy = filePath;
    SupportedFileCategoriesEnum category = FileManager::determineFileCategoryByExtension(filePathCopy);
    std::string file = filePath.toStdString();

    // A snapshot names its machine: with none running, one is started for it
    if (!_emulator && category == FileSnapshot)
    {
        qDebug() << "Auto-starting emulator for file:" << filePath;

        // An SPG program starts TS-Conf directly (every entry - menus, drag and drop,
        // command line, automation's open request - comes through here)
        if (category == FileSnapshot && filePath.toLower().endsWith(".spg"))
        {
            _nextEmulatorModel = LoaderSPG::kModel;
            _nextEmulatorRamKb = LoaderSPG::kRamKb;
        }
        else if (category == FileSnapshot && filePath.toLower().endsWith(".nex"))
        {
            _nextEmulatorModel = LoaderNex::kModel;
            _nextEmulatorRamKb = LoaderNex::kRamKb;
        }

        toggleEmulatorStartStop();
        _nextEmulatorModel.clear();
        _nextEmulatorRamKb = 128;
    }

    switch (category)
    {
        case FileROM:
            qWarning() << "ROM loading not implemented:" << filePath;
            break;
        case FileSnapshot:
            // An RZX recording plays on the machine its start snapshot names
            if (_emulator && filePath.toLower().endsWith(".rzx"))
            {
                if (playRzxFile(file) && _statusBarManager)
                    _statusBarManager->resetFpsMeasurement();
                _lastFrameCount = 0;
                break;
            }
            // An SZX file names its machine, an SPG runs on TS-Conf only: another model is replaced by the one the file
            // needs first (as the Machine menu does, media follow). Choosing the file here is the explicit request, so
            // the window switches whatever the automation default is
            if (_emulator && (filePath.toLower().endsWith(".szx") || filePath.toLower().endsWith(".spg") ||
                           filePath.toLower().endsWith(".nex")))
            {
                EmulatorContext* runningContext = _emulator->GetContext();
                if (!runningContext)
                    break;  // removed by automation; the queued unbind follows
                // A ZX-Poly module takes a .zxp only: never replaced by another model, never given a single-machine snapshot
                if (snapshot::IsZXPolyModule(*runningContext))
                {
                    QMessageBox::warning(this, tr("Load Snapshot"),
                                         QString::fromStdString(snapshot::ZXPolyRefusal(filePath.right(3).toLower().toStdString())));
                    break;
                }
                // A NEX runs under NextZXOS: the launcher boots a fresh Next first (seconds of firmware), so it runs on
                // the actions worker as the handheld menu's open does, never blocking this thread
                if (filePath.toLower().endsWith(".nex"))
                {
                    openSnapshotAsync(filePath);
                    break;
                }
                SnapshotLauncher::Need need;
                std::string error;
                if (!SnapshotLauncher::NeedOf(file, runningContext->config.mem_model, runningContext->config.ramsize, need, error))
                {
                    QMessageBox::warning(this, tr("Load Snapshot"), QString::fromStdString(error));
                    break;
                }
                if (need.differs && !need.model.empty())
                {
                    qInfo() << "The file needs" << QString::fromStdString(need.description) << "- replacing the running"
                            << QString::fromStdString(szx::DescribeModel(runningContext->config.mem_model, runningContext->config.ramsize));
                    if (!switchMachineModel(need.model, need.ramKb))
                        break;
                }
            }
            if (_emulator)
            {
                bool result = _emulator->LoadSnapshot(file);
                if (!result)
                {
                    qWarning() << "Failed to load snapshot:" << filePath;
                    // The snapshot pipeline refused it (the machine cannot take it in its current state, ...): say why
                    const snapshot::Report& report = _emulator->LastSnapshotReport();
                    if (report.refused)
                        QMessageBox::warning(this, tr("Load Snapshot"), QString::fromStdString(report.reason));
                }
                else
                {
                    if (_statusBarManager)
                        _statusBarManager->resetFpsMeasurement();  // Snapshot replaces the frame counter
                    const snapshot::Report& report = _emulator->LastSnapshotReport();
                    if (report.commit != "legacy")
                        statusBar()->showMessage(
                            tr("Snapshot loaded by the %1 commit").arg(QString::fromStdString(report.commit)), 5000);
                }
                _lastFrameCount = 0;
            }
            else
            {
                qWarning() << "Cannot load snapshot - emulator not running:" << filePath;
            }
            break;
        case FileSymbol:
            if (_emulator && _emulator->GetDebugManager())
            {
                _emulator->GetDebugManager()->GetLabelManager()->LoadLabels(file);
            }
            else
            {
                qWarning() << "Cannot load symbols - emulator not running:" << filePath;
            }
            break;
        case FileUnknown:
        default:
            qWarning() << "Unsupported file type:" << filePath;
            break;
    };
}

void MainWindow::openSnapshotAsync(const QString& filePath)
{
    if (!_emulator)
        return;
    StateNode params = StateNode::Object();
    params["path"] = StateNode(filePath.toStdString());
    params["kind"] = StateNode(std::string("snapshot"));
    params["switch_model"] = StateNode(true);  // choosing the file here is the explicit request for its machine
    actions::ActionValue value;
    value.params = std::move(params);
    actions::ActionOrigin origin;
    origin.origin = execution::Origin::Gui;
    origin.identity = "gui:open";
    origin.client = "open dialog";
    statusBar()->showMessage(tr("Opening %1...").arg(QFileInfo(filePath).fileName()));
    QPointer<MainWindow> self(this);
    actions::ActionRegistry::Instance().Submit(
        "media.open", std::move(value), _emulator->GetId(), std::move(origin), [self](actions::ActionResult result) {
            const bool ok = result.ok;
            const QString text = QString::fromStdString(result.message);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, ok, text] {
                    if (!self)
                        return;
                    self->statusBar()->clearMessage();
                    if (!ok)
                    {
                        QMessageBox::warning(self, tr("Load Snapshot"), text);
                        return;
                    }
                    if (self->_statusBarManager)
                        self->_statusBarManager->resetFpsMeasurement();  // the snapshot replaces the frame counter
                    self->_lastFrameCount = 0;
                },
                Qt::QueuedConnection);
        });
}

void MainWindow::placeMedium(const QString& filePath, const FileClass& fileClass, bool mountOnly, LoadOrigin origin,
                             const std::string& slot)
{
    const std::string file = filePath.toStdString();
    MediaPlan plan = MediaTargets::Plan(_emulator ? _emulator->GetContext() : nullptr, fileClass);
    if (plan.Refused())
    {
        refuseFile(filePath, QString::fromStdString(plan.refusal), origin);
        return;
    }

    // No machine yet: a floppy image boots a Pentagon 128 (TR-DOS), a tape the default machine.
    // A CD, hard-disk or card image never gets here: the plan refused it
    bool freshlyStarted = false;
    if (plan.targets.front().action == MediaTarget::Action::NewMachine)
    {
        const MediaTarget start = plan.targets.front();
        qDebug() << "Auto-starting emulator for file:" << filePath;
        if (start.as == FileKind::Floppy && _autostartDisks && !mountOnly)
            _nextEmulatorModel = "Pentagon";
        toggleEmulatorStartStop();
        _nextEmulatorModel.clear();
        _nextEmulatorRamKb = 128;
        freshlyStarted = true;
        if (!_emulator)
            return;
        plan = MediaTargets::Plan(_emulator->GetContext(), fileClass);
        if (plan.Refused())
        {
            refuseFile(filePath, QString::fromStdString(plan.refusal), origin);
            return;
        }
    }

    // The slot: the user's pick, the plan's default, else ask (the chooser calls back with the pick)
    int index = -1;
    if (!slot.empty())
    {
        for (size_t i = 0; i < plan.targets.size(); i++)
        {
            if (plan.targets[i].slotId == slot)
                index = static_cast<int>(i);
        }
        if (index < 0)
        {
            refuseFile(filePath, tr("%1 does not take it any more").arg(QString::fromStdString(slot)), origin);
            return;
        }
    }
    else if (plan.defaultTarget >= 0)
    {
        index = plan.defaultTarget;
    }
    else if (origin == LoadOrigin::Unattended)
    {
        qInfo() << "Several slots take" << filePath << "(" << QString::fromStdString(plan.SlotList())
                << "): no one to ask, the first one -" << QString::fromStdString(plan.targets.front().slotId);
        index = 0;
    }
    else if (origin == LoadOrigin::Drop)
    {
        // A quick drop: no one to ask and a chooser would hang about until clicked. It goes to the
        // slot a folder or image most likely belongs in, and the overlay shows where, then fades
        index = QuickDropTarget(plan);
    }
    else
    {
        _pendingPlacement = {filePath, mountOnly, origin, true};
        _dropOverlay->showChooser(dropArea(), QFileInfo(filePath).fileName(), plan);
        return;
    }
    if (origin == LoadOrigin::Drop && slot.empty() && plan.targets.size() > 1)
        _dropOverlay->showConfirm(dropArea(), QFileInfo(filePath).fileName(), plan, index);
    const MediaTarget& target = plan.targets[static_cast<size_t>(index)];

    switch (target.as)
    {
        case FileKind::Floppy:
        {
            // fdd.a .. fdd.d. Quick reset into TR-DOS only from drive A of a running machine;
            // paused or stopped machines just mount
            const uint8_t drive = static_cast<uint8_t>(target.slotId.back() - 'a');
            if (RefusedWhileRecording(this, *_emulator, Emulator::MediaChange::LoadDisk, drive, file))
                return;
            // The same image in another drive (a drop that went to D by mistake, then to A): moved, not refused
            // as "already in slot" (FloppyMove)
            if (EmulatorContext* context = _emulator->GetContext())  // lifetime-ok: held by _emulator
            {
                const int holder = FloppyMove::DriveHolding(context->coreState.diskFilePaths, drive, file);
                std::string ejectError;
                if (holder >= 0 && !_emulator->EjectDisk(static_cast<uint8_t>(holder), false, &ejectError))
                {
                    refuseFile(filePath,
                               tr("it is in drive %1, which cannot give it up: %2")
                                   .arg(QChar('A' + holder), QString::fromStdString(ejectError)),
                               origin);
                    return;
                }
                if (holder >= 0)
                    qInfo() << "Moved" << filePath << "from drive" << QChar('A' + holder) << "to drive"
                            << QChar('A' + drive);
            }
            const bool autostart = target.autostart && _autostartDisks && !mountOnly &&
                                   (freshlyStarted || (_emulator->IsRunning() && !_emulator->IsPaused()));
            std::string error;
            bool loaded = false;
            if (autostart)
            {
                const Emulator::DiskAutostartResult started = _emulator->AutostartDisk(file, drive);
                loaded = started.mounted;
                error = started.message;
            }
            else
            {
                loaded = _emulator->LoadDisk(file, drive, &error);
            }
            if (!loaded)
                refuseFile(filePath, QString::fromStdString(error), origin);
            break;
        }
        case FileKind::Tape:
        {
            if (RefusedWhileRecording(this, *_emulator, Emulator::MediaChange::LoadTape, 0, file))
                return;
            std::string error;
            if (!_emulator->LoadTape(file, &error))
                refuseFile(filePath, QString::fromStdString(error), origin);
            break;
        }
        default:
        {
            // A folder (a FAT volume, an audio CD of MP3 / FLAC / WAV files): built off the UI
            // thread by the media panel's folder worker (BUGS.md #3), with its pending row and
            // completion refresh - a large music folder takes seconds to decode
            if (plan.file.folder && mediaPanelWindow)
            {
                QString busy;
                if (!mediaPanelWindow->insertFolder(target.slotId, filePath, &busy))
                    refuseFile(filePath, busy, origin);
                else
                    qInfo() << "Building" << QString::fromStdString(target.slotId) << "from the folder" << filePath;
                break;
            }
            // A hard disk, a card or a CD image: the media manager inserts it (async: the UI does not
            // wait for the slot's swap delay)
            const MediaReply reply = MediaTargets::Apply(_emulator->GetContext(), plan, static_cast<size_t>(index),
                                                         {{"async", "true"}});
            if (!reply.result.Ok())
                refuseFile(filePath, QString::fromStdString(reply.result.message), origin);
            else
                qInfo() << "Inserted into" << QString::fromStdString(reply.slot) << ":" << filePath;
            break;
        }
    }
}

void MainWindow::refuseFile(const QString& filePath, const QString& reason, LoadOrigin origin)
{
    const QString name = QFileInfo(filePath).fileName();
    qWarning() << "Not opened:" << name << "-" << reason;
    if (origin == LoadOrigin::Drop)
        _dropOverlay->showRefusal(dropArea(), name, reason, 2500);
    else if (origin == LoadOrigin::Interactive)
        QMessageBox::information(this, tr("Open File"), tr("%1: %2").arg(name, reason));
}

void MainWindow::dropFiles(const QStringList& paths, bool mountOnly)
{
    // Under an automation session the machine takes nothing from the GUI (execution arbiter design §6a)
    if (_remoteControl && _remoteControl->active())
    {
        if (_hudModel)
        {
            HudToastRequest toast;
            toast.title = tr("Under remote control").toStdString();
            toast.body = tr("An automation session controls this emulator: take control back first").toStdString();
            toast.dedupKey = "remote-control-refused";
            _hudModel->notify(toast);
        }
        return;
    }

    if (paths.isEmpty())
        return;
    if (paths.size() == 1 || !_emulator)
    {
        loadFile(paths.first(), mountOnly, LoadOrigin::Drop);
        return;
    }

    // A set of floppy images: drive A, B, C, D in order
    std::vector<FileClass> classes;
    for (const QString& path : paths)
    {
        classes.push_back(MediaTargets::Classify(path.toStdString()));
        if (classes.back().folder || classes.back().kinds.empty() || classes.back().kinds.front() != FileKind::Floppy)
        {
            loadFile(paths.first(), mountOnly, LoadOrigin::Drop);  // not a disk set: the first file only
            return;
        }
    }
    std::vector<std::string> drives;
    for (const MediaTarget& target : MediaTargets::Plan(_emulator->GetContext(), classes.front()).targets)
    {
        if (target.as == FileKind::Floppy)
            drives.push_back(target.slotId);
    }
    std::sort(drives.begin(), drives.end());
    const int placed = std::min(static_cast<int>(paths.size()), static_cast<int>(drives.size()));
    for (int i = placed - 1; i >= 0; i--)  // drive A last: its autostart boots the whole set
        placeMedium(paths[i], classes[static_cast<size_t>(i)], mountOnly, LoadOrigin::Drop, drives[static_cast<size_t>(i)]);
    if (static_cast<size_t>(paths.size()) > drives.size())
        refuseFile(paths[placed], tr("this machine has %n floppy drive(s)", nullptr, static_cast<int>(drives.size())),
                   LoadOrigin::Drop);
}

QRect MainWindow::dropArea() const
{
    QWidget* area = ui->contentFrame;
    return QRect(area->mapToGlobal(QPoint(0, 0)), area->size());
}

void MainWindow::showDropVerdict(const QString& filePath, const QString& refusal)
{
    _dragActive = true;
    _dragPath = filePath;
    _dropHoldTimer.stop();
    if (filePath.isEmpty() && !refusal.isEmpty())
    {
        // The drag names no file that can be opened (DropPaths): why, at once
        ui->contentFrame->setStyleSheet("border: 2px solid red;");
        _dropOverlay->showRefusal(dropArea(), tr("Dragged file"), refusal);
        return;
    }
    if (filePath.isEmpty())
    {
        ui->contentFrame->setStyleSheet("border: 2px solid #3daee9;");
        return;
    }
    const MediaPlan plan =
        MediaTargets::Plan(_emulator ? _emulator->GetContext() : nullptr, MediaTargets::Classify(filePath.toStdString()));
    if (plan.Refused())
    {
        // Nothing takes the file: say so at once, over the screen
        ui->contentFrame->setStyleSheet("border: 2px solid red;");
        _dropOverlay->showRefusal(dropArea(), QFileInfo(filePath).fileName(), QString::fromStdString(plan.refusal));
        return;
    }
    ui->contentFrame->setStyleSheet("border: 2px solid #3daee9;");
    // One target: nothing to choose. Several: the drop zones after a 1.5 s hold (Alt / Option: at once)
    if (plan.targets.size() > 1 && plan.targets.front().action == MediaTarget::Action::Insert)
        _dropHoldTimer.start(QGuiApplication::keyboardModifiers().testFlag(Qt::AltModifier) ? 1 : 1500);
}

void MainWindow::clearDropVerdict()
{
    ui->contentFrame->setStyleSheet("border: none;");
    _dropHoldTimer.stop();
    _dragActive = false;
}

void MainWindow::onDropDragLeft()
{
    // The overlay appearing under the cursor takes the drag from the window: that is no leave
    if (_dropOverlay && _dropOverlay->isVisible() && _dropOverlay->geometry().contains(QCursor::pos()))
    {
        _dropHoldTimer.stop();
        return;
    }
    if (_dropOverlay && _dropOverlay->mode() == DropTargetOverlay::Mode::Refusal)
        _dropOverlay->dismiss();
    clearDropVerdict();
}

void MainWindow::connectScreenDrops()
{
    connect(_screenWrapper, &DeviceScreenWrapper::dragEntered, this,
            [this](const QString& filePath, const QString& refusal) { showDropVerdict(filePath, refusal); });
    connect(_screenWrapper, &DeviceScreenWrapper::dragLeft, this, [this]() { onDropDragLeft(); });
    connect(_screenWrapper, &DeviceScreenWrapper::filesDropped, this, &MainWindow::onFilesDropped);
}

void MainWindow::onFilesDropped(const QStringList& paths, const QString& refusal)
{
    clearDropVerdict();
    if (paths.isEmpty())
    {
        // Files the drop could not name (DropPaths): why, over the screen, instead of "file not found: ''"
        if (!refusal.isEmpty())
            _dropOverlay->showRefusal(dropArea(), tr("Dropped file"), refusal, 2500);
        return;
    }
    // Shift held while dropping = mount a disk without autostart. After the drop event returns: the slot chooser
    // may open
    const bool mountOnly = QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);
    QTimer::singleShot(0, this, [this, paths, mountOnly]() { dropFiles(paths, mountOnly); });
}

void MainWindow::insertMediumDialog()
{
    const QString filePath = QFileDialog::getOpenFileName(this, tr("Insert Medium"), _lastDirectory, tr("All Files (*)"));
    if (filePath.isEmpty())
        return;
    saveLastDirectory(filePath);
    const FileClass fileClass = MediaTargets::Classify(filePath.toStdString());
    if (!_emulator || fileClass.kinds.empty() || !MediaTargets::IsMedium(fileClass.kinds.front()))
    {
        loadFile(filePath, false, LoadOrigin::Interactive);  // a snapshot, a refusal, or a machine to start
        return;
    }
    const MediaPlan plan = MediaTargets::Plan(_emulator->GetContext(), fileClass);
    if (plan.Refused())
    {
        refuseFile(filePath, QString::fromStdString(plan.refusal), LoadOrigin::Interactive);
        return;
    }
    // The dialog's point is the choice: every target, even with a default
    _pendingPlacement = {filePath, false, LoadOrigin::Interactive, true};
    _dropOverlay->showChooser(dropArea(), QFileInfo(filePath).fileName(), plan);
}

void MainWindow::saveSnapshotDialog(const QString& preferred)
{
    // Check if emulator is running
    if (!_emulator)
    {
        qDebug() << "No emulator running, cannot save snapshot";
        return;
    }

    // The formats the machine can be saved in NOW: the dialog offers those only (a Pentagon 512 only .szx, a Sprinter at the DSS
    // prompt none). SZX first: it keeps the most state (MEMPTR, the frame position, AY, Beta 128)
    const std::vector<SaveSnapshotChoices::Choice> all = SaveSnapshotChoices::Build(_emulator->SnapshotSaveFormats());
    const std::vector<SaveSnapshotChoices::Choice> offered = SaveSnapshotChoices::Offered(all, preferred);
    if (offered.empty())
    {
        QMessageBox::warning(this, tr("Save Snapshot"),
                             tr("This machine cannot be saved as a snapshot now.\n\n%1").arg(SaveSnapshotChoices::Refusals(all)));
        return;
    }
    QStringList filters;
    for (const SaveSnapshotChoices::Choice& choice : offered)
        filters << choice.filter;

    // The format follows the extension; the dialog starts with the first offered one
    QString selectedFilter;
    QString filePath = QFileDialog::getSaveFileName(this, tr("Save Snapshot"),
                                                    _lastSaveDirectory + "/snapshot." + offered.front().extension,
                                                    filters.join(";;"), &selectedFilter);

    if (!filePath.isEmpty())
    {
        // No known extension: take the one of the chosen filter
        const QString lower = filePath.toLower();
        if (!lower.endsWith(".szx") && !lower.endsWith(".z80") && !lower.endsWith(".sna"))
        {
            QString extension = offered.front().extension;
            for (const SaveSnapshotChoices::Choice& choice : offered)
            {
                if (selectedFilter == choice.filter)
                    extension = choice.extension;
            }
            filePath += "." + extension;
        }

        // Save directory to settings (separate from open directory)
        QFileInfo fileInfo(filePath);
        _lastSaveDirectory = fileInfo.absolutePath();
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        settings.setValue("LastSaveDirectory", _lastSaveDirectory);

        // Save the snapshot; a refusal (a format typed over the dialog's filter) says why
        const bool result = _emulator->SaveSnapshot(filePath.toStdString());

        if (result)
        {
            qDebug() << "Snapshot saved successfully:" << filePath;
        }
        else
        {
            qDebug() << "Failed to save snapshot:" << filePath;
            QMessageBox::warning(this, tr("Save Failed"),
                                 tr("Could not save the snapshot to:\n%1\n\n%2")
                                     .arg(filePath, QString::fromStdString(_emulator->LastSaveResult().reason)));
        }
    }
}

void MainWindow::saveDiskDialog()
{
    // Check if emulator is running
    if (!_emulator)
    {
        qDebug() << "No emulator running, cannot save disk";
        return;
    }

    // Get the current disk image from the FDC
    EmulatorContext* context = _emulator->GetContext();
    if (!context || !context->pBetaDisk)
    {
        qDebug() << "No Beta Disk interface available";
        QMessageBox::warning(this, tr("Save Failed"), tr("No Beta Disk interface available."));
        return;
    }

    WD1793* fdc = context->pBetaDisk;
    FDD* drive = fdc->getDrive();
    if (!drive)
    {
        qDebug() << "No drive selected";
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk drive selected."));
        return;
    }

    DiskImage* diskImage = drive->getDiskImage();
    if (!diskImage)
    {
        qDebug() << "No disk loaded";
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk image loaded in the current drive."));
        return;
    }

    // Get original file path from DiskImage
    std::string originalPath = diskImage->getFilePath();
    if (originalPath.empty())
    {
        // No original path - redirect to Save As TRD
        saveDiskAsTRDDialog();
        return;
    }

    // Save in the format of the original file. TRD and SCL hold only 16 x 256-byte TR-DOS tracks and refuse
    // anything else; in that case Emulator::SaveDisk writes a lossless UDI next to the original instead.
    Emulator::DiskSaveResult result = _emulator->SaveDisk(drive->getDriveId(), originalPath, true);

    if (result.saved && !result.retargeted)
    {
        qDebug() << "Disk saved successfully:" << QString::fromStdString(result.savedPath);
        return;
    }

    if (result.saved && result.retargeted)
    {
        qDebug() << "Disk re-targeted to UDI:" << QString::fromStdString(result.savedPath);
        QMessageBox::information(this, tr("Saved as UDI"),
                                 tr("%1\n\nThe original file was left untouched and the disk was saved losslessly as:\n%2")
                                     .arg(QString::fromStdString(result.reason), QString::fromStdString(result.savedPath)));
        return;
    }

    qDebug() << "Failed to save disk:" << QString::fromStdString(originalPath);
    QString detail = result.reason.empty() ? QString() : "\n" + QString::fromStdString(result.reason);
    QMessageBox::warning(this, tr("Save Failed"),
                         tr("Failed to save disk to:\n%1%2").arg(QString::fromStdString(originalPath), detail));
}

void MainWindow::saveDiskAsUDIDialog()
{
    if (!_emulator)
    {
        qDebug() << "No emulator running, cannot save disk";
        return;
    }

    EmulatorContext* context = _emulator->GetContext();
    if (!context || !context->pBetaDisk)
    {
        QMessageBox::warning(this, tr("Save Failed"), tr("No Beta Disk interface available."));
        return;
    }

    FDD* drive = context->pBetaDisk->getDrive();
    DiskImage* diskImage = drive ? drive->getDiskImage() : nullptr;
    if (!diskImage)
    {
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk image loaded in the current drive."));
        return;
    }

    QString filePath = QFileDialog::getSaveFileName(this, tr("Save Disk Image as UDI"), _lastSaveDirectory + "/disk.udi",
                                                    tr("UDI Disk Images (*.udi);;All Files (*)"));
    if (filePath.isEmpty())
    {
        return;
    }

    if (!filePath.toLower().endsWith(".udi"))
    {
        filePath += ".udi";
    }

    QFileInfo fileInfo(filePath);
    _lastSaveDirectory = fileInfo.absolutePath();
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
    settings.setValue("LastSaveDirectory", _lastSaveDirectory);

    // Through the media manager: the drive's disk now stands for this file
    Emulator::DiskSaveResult result = _emulator->SaveDisk(drive->getDriveId(), filePath.toStdString(), false);
    if (result.saved)
    {
        qDebug() << "Disk saved as UDI successfully:" << filePath;
    }
    else
    {
        QString detail = result.reason.empty() ? QString() : "\n" + QString::fromStdString(result.reason);
        QMessageBox::warning(this, tr("Save Failed"), tr("Failed to save disk to:\n%1%2").arg(filePath, detail));
    }
}

void MainWindow::saveDiskAsTRDDialog()
{
    // Check if emulator is running
    if (!_emulator)
    {
        qDebug() << "No emulator running, cannot save disk";
        return;
    }

    // Get the current disk image from the FDC
    EmulatorContext* context = _emulator->GetContext();
    if (!context || !context->pBetaDisk)
    {
        qDebug() << "No Beta Disk interface available";
        QMessageBox::warning(this, tr("Save Failed"), tr("No Beta Disk interface available."));
        return;
    }

    WD1793* fdc = context->pBetaDisk;
    FDD* drive = fdc->getDrive();
    if (!drive)
    {
        qDebug() << "No drive selected";
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk drive selected."));
        return;
    }

    DiskImage* diskImage = drive->getDiskImage();
    if (!diskImage)
    {
        qDebug() << "No disk loaded";
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk image loaded in the current drive."));
        return;
    }

    // Show a file save dialog using the last save directory
    QString filePath = QFileDialog::getSaveFileName(this, tr("Save Disk Image"), _lastSaveDirectory + "/disk.trd",
                                                    tr("TRD Disk Images (*.trd);;All Files (*)"));

    if (!filePath.isEmpty())
    {
        // Ensure .trd extension
        if (!filePath.toLower().endsWith(".trd"))
        {
            filePath += ".trd";
        }

        // Save directory to settings
        QFileInfo fileInfo(filePath);
        _lastSaveDirectory = fileInfo.absolutePath();
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        settings.setValue("LastSaveDirectory", _lastSaveDirectory);

        // Through the media manager: the drive's disk now stands for this file.
        // No UDI retarget: the user asked for TRD; a refusal says why
        Emulator::DiskSaveResult result = _emulator->SaveDisk(drive->getDriveId(), filePath.toStdString(), false);

        if (result.saved)
        {
            qDebug() << "Disk saved as TRD successfully:" << filePath;
        }
        else
        {
            qDebug() << "Failed to save disk as TRD:" << filePath;
            QString detail = result.reason.empty() ? QString() : "\n" + QString::fromStdString(result.reason);
            QMessageBox::warning(this, tr("Save Failed"), tr("Failed to save disk to:\n%1%2").arg(filePath, detail));
        }
    }
}

void MainWindow::saveDiskAsSCLDialog()
{
    // Check if emulator is running
    if (!_emulator)
    {
        qDebug() << "No emulator running, cannot save disk";
        return;
    }

    // Get the current disk image from the FDC
    EmulatorContext* context = _emulator->GetContext();
    if (!context || !context->pBetaDisk)
    {
        qDebug() << "No Beta Disk interface available";
        QMessageBox::warning(this, tr("Save Failed"), tr("No Beta Disk interface available."));
        return;
    }

    WD1793* fdc = context->pBetaDisk;
    FDD* drive = fdc->getDrive();
    if (!drive)
    {
        qDebug() << "No drive selected";
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk drive selected."));
        return;
    }

    DiskImage* diskImage = drive->getDiskImage();
    if (!diskImage)
    {
        qDebug() << "No disk loaded";
        QMessageBox::warning(this, tr("Save Failed"), tr("No disk image loaded in the current drive."));
        return;
    }

    // Show a file save dialog using the last save directory
    QString filePath =
        QFileDialog::getSaveFileName(this, tr("Save Disk Image as SCL"), _lastSaveDirectory + "/disk.scl",
                                     tr("SCL Disk Images (*.scl);;All Files (*)"));

    if (!filePath.isEmpty())
    {
        // Ensure .scl extension
        if (!filePath.toLower().endsWith(".scl"))
        {
            filePath += ".scl";
        }

        // Save directory to settings
        QFileInfo fileInfo(filePath);
        _lastSaveDirectory = fileInfo.absolutePath();
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        settings.setValue("LastSaveDirectory", _lastSaveDirectory);

        // Through the media manager: the drive's disk now stands for this file.
        // No UDI retarget: the user asked for SCL; a refusal says why
        Emulator::DiskSaveResult result = _emulator->SaveDisk(drive->getDriveId(), filePath.toStdString(), false);

        if (result.saved)
        {
            qDebug() << "Disk saved as SCL successfully:" << filePath;
        }
        else
        {
            qDebug() << "Failed to save disk as SCL:" << filePath;
            QString detail = result.reason.empty() ? QString() : "\n" + QString::fromStdString(result.reason);
            QMessageBox::warning(this, tr("Save Failed"), tr("Failed to save disk to:\n%1%2").arg(filePath, detail));
        }
    }
}

void MainWindow::resetEmulator()
{
    doReset(false);
}

void MainWindow::hardResetEmulator()
{
    doReset(true);
}

void MainWindow::doReset(bool hard)
{
    if (_emulator)
    {
        // Reset handles pause/resume internally to avoid race conditions; hard adds the power cycle
        _emulator->ResetFromHost(hard);
        _lastFrameCount = 0;
        if (_statusBarManager)
            _statusBarManager->resetFpsMeasurement();  // Frame counter restarts from 0

        // Update menu states
        updateMenuStates();
    }
}

void MainWindow::requestMni()
{
    if (_emulator)
    {
        // RequestMNI handles pause/resume internally to avoid race conditions;
        // plain NMI on non-Scorpion models
        _emulator->RequestMNI();
    }
}

// region <Menu action handlers>

void MainWindow::handleStartEmulator()
{
    // Menu "Start" action should ONLY start a new emulator instance
    // It should not resume a paused emulator (that's what Resume is for)
    if (_emulator == nullptr)
    {
        toggleEmulatorStartStop();
    }
    else
    {
        qDebug() << "Emulator already running. Use Stop or Resume instead.";
    }
}

void MainWindow::handlePauseEmulator()
{
    if (_emulator && _emulator->IsRunning() && !_emulator->IsPaused())
    {
        std::string emulatorId = _emulator->GetId();
        _emulatorManager->PauseEmulator(emulatorId, execution::Origin::Gui);  // Use EmulatorManager for lifecycle
        updateMenuStates();
        qDebug() << "Emulator paused";
    }
}

void MainWindow::handleResumeEmulator()
{
    if (_emulator && _emulator->IsPaused())
    {
        std::string emulatorId = _emulator->GetId();
        _emulatorManager->ResumeEmulator(emulatorId, execution::Origin::Gui);  // Use EmulatorManager for lifecycle
        updateMenuStates();
        qDebug() << "Emulator resumed";
    }
}

void MainWindow::handleStopEmulator()
{
    if (_emulator)
    {

        // Stop emulator first (it's running)
        std::string emulatorId = _emulator->GetId();
        _emulatorManager->StopEmulator(emulatorId);

        // Use canonical release flow (unbinds, clears all pointers, removes from manager)
        releaseEmulator();

        _lastFrameCount = 0;

        qDebug() << "Emulator stopped and cleaned up";

        // Check if there are other running emulators to adopt
        qDebug() << "MainWindow::handleStopEmulator - Checking for remaining emulators";
        tryAdoptRemainingEmulator();
        qDebug() << "MainWindow::handleStopEmulator - Method completed";
    }
}

void MainWindow::handleSpeedMultiplierChanged(int multiplier)
{
    if (_emulator)
    {
        // Through Emulator, not Core: it keeps the TTD contract (refused while
        // recording, invalidates a retained session on a real change)
        const bool applied = _emulator->SetSpeedMultiplier(static_cast<uint8_t>(multiplier));
        qDebug() << "Speed multiplier" << multiplier << "x" << (applied ? "set" : "refused (TTD recording)");
        // A refused click already moved the exclusive check mark
        updateMenuStates();
    }
}

void MainWindow::handleTurboModeToggled(bool enabled)
{
    if (_emulator)
    {
        EmulatorContext* context = _emulator->GetContext();
        FeatureManager* featureManager = context ? context->pFeatureManager : nullptr;
        if (featureManager)
        {
            // Routed through FeatureManager (not Core::EnableTurboMode directly) so the
            // TTD-recording lock applies here the same way it does to fasttape/turbotape/
            // fastdisk: setFeature() refuses to enable turbo mode while recording is active.
            const bool applied = featureManager->setFeature(Features::kTurboMode, enabled);
            qDebug() << "Turbo mode" << (enabled ? "enable" : "disable") << (applied ? "applied" : "refused (TTD recording)");
        }
        // A refused toggle already flipped the checkable action
        updateMenuStates();
    }
}

void MainWindow::handleTapeTrapsToggled(bool enabled)
{
    if (_emulator)
    {
        EmulatorContext* context = _emulator->GetContext();
        FeatureManager* featureManager = context ? context->pFeatureManager : nullptr;
        if (featureManager)
        {
            // Live toggle: the trap arm state is evaluated lazily on every
            // LD-BYTES invocation (design §6.1), so a feature write takes
            // effect on the next ROM loader call — no reset or pause needed
            featureManager->setFeature(Features::kFastTape, enabled);
            qDebug() << "Fast tape loading" << (enabled ? "enabled" : "disabled");
        }
    }
}

void MainWindow::handleTurboTapeToggled(bool enabled)
{
    if (_emulator)
    {
        EmulatorContext* context = _emulator->GetContext();
        FeatureManager* featureManager = context ? context->pFeatureManager : nullptr;
        if (featureManager)
        {
            // Live toggle: the controller evaluates the feature every frame
            // (design §6.1 E4), so a feature write takes effect at the next
            // frame boundary — engaged warp also stands down the same way
            featureManager->setFeature(Features::kTurboTape, enabled);
            qDebug() << "Turbo tape loading" << (enabled ? "enabled" : "disabled");
        }
    }
}

void MainWindow::handleFastDiskToggled(bool enabled)
{
    if (_emulator)
    {
        EmulatorContext* context = _emulator->GetContext();
        FeatureManager* featureManager = context ? context->pFeatureManager : nullptr;
        if (featureManager)
        {
            featureManager->setFeature(Features::kFastDisk, enabled);
            qDebug() << "Fast disk loading" << (enabled ? "enabled" : "disabled");
        }
    }
}

void MainWindow::handleContentionToggled(bool enabled)
{
    if (_emulator)
    {
        EmulatorContext* context = _emulator->GetContext();
        FeatureManager* featureManager = context ? context->pFeatureManager : nullptr;
        if (featureManager && !featureManager->setFeature(Features::kContention, enabled))
            qDebug() << "Memory contention switch refused (TTD timeline bound)";
    }
    _menuManager->updateMenuStates(_emulator);  // the menu shows what the core kept
}

void MainWindow::handleLowLatencyToggled(bool enabled)
{
    // The feature change reaches the audio device and the screen through NC_FEATURE_CHANGED
    if (FeatureManager* featureManager = _emulator ? _emulator->GetFeatureManager() : nullptr)
        featureManager->setFeature(Features::kLowLatency, enabled);
    _menuManager->updateMenuStates(_emulator);
}

void MainWindow::handleFrontPanelTurboToggled(bool on)
{
    if (_emulator)
        _emulator->SetFrontPanelSwitch(FrontPanelSwitch::Turbo, on);
    _menuManager->updateMenuStates(_emulator);  // the menu shows what the machine kept
}

void MainWindow::handleFrontPanelCpmToggled(bool on)
{
    if (_emulator)
        _emulator->SetFrontPanelSwitch(FrontPanelSwitch::Cpm, on);
    _menuManager->updateMenuStates(_emulator);
}

void MainWindow::handleAutostartDisksToggled(bool enabled)
{
    _autostartDisks = enabled;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
    settings.setValue("AutostartDisks", enabled);
    qDebug() << "Disk autostart" << (enabled ? "enabled" : "disabled");
}

bool MainWindow::cardStepInDebugger(const char* kind, uint16_t address)
{
    // The Embedded debugger shown with a sound card's tab in front: the step is that card's (its window says why a
    // refused one did not run)
    if (debuggerWindow == nullptr || !debuggerWindow->isVisible() || !IsCardCpu(debuggerWindow->currentCpu()))
        return false;
    QString error;
    debuggerWindow->cardStep(kind, address, &error);
    if (!error.isEmpty())
        statusBar()->showMessage(tr("Card step: %1").arg(error), 5000);
    return true;
}

void MainWindow::handleStepIn()
{
    if (cardStepInDebugger("in"))
        return;
    if (_emulator)
    {
        _emulator->RunSingleCPUCycle(false);
        qDebug() << "Step in executed";
    }
}

void MainWindow::handleStepOver()
{
    if (cardStepInDebugger("over"))
        return;
    if (_emulator)
    {
        _emulator->StepOver();
        qDebug() << "Step over executed";
    }
}

void MainWindow::handleStepOut()
{
    if (cardStepInDebugger("out"))
        return;
    submitGuiAction("run.step_out");
}

void MainWindow::handleRunToCursor()
{
    const std::optional<uint16_t> cursor =
        debuggerWindow != nullptr ? debuggerWindow->disassembler()->cursorAddress() : std::nullopt;
    if (!cursor)
    {
        statusBar()->showMessage(tr("Run to cursor: the disassembly has no cursor row, click one first"), 5000);
        return;
    }
    if (cardStepInDebugger("to", *cursor))
        return;
    StateNode params = StateNode::Object();
    params["addr"] = static_cast<int>(*cursor);
    submitGuiAction("run.to_cursor", std::move(params));
}

void MainWindow::submitGuiAction(const char* id, StateNode params)
{
    if (!_emulator)
        return;
    actions::ActionOrigin origin;
    origin.origin = execution::Origin::Gui;
    origin.identity = "gui:menu";
    origin.client = "menu";
    QPointer<MainWindow> self(this);
    // The actions worker runs it (a run never blocks the GUI thread); a refusal goes to the status bar
    actions::ActionValue value;
    value.params = std::move(params);
    actions::ActionRegistry::Instance().Submit(id, std::move(value), _emulator->GetId(), std::move(origin),
                                               [self](actions::ActionResult result) {
                                                   if (result.ok)
                                                       return;
                                                   const QString text = QString::fromStdString(result.message);
                                                   QMetaObject::invokeMethod(
                                                       QCoreApplication::instance(),
                                                       [self, text] {
                                                           if (self)
                                                               self->statusBar()->showMessage(text, 5000);
                                                       },
                                                       Qt::QueuedConnection);
                                               });
}

void MainWindow::handleToggleBreakpoint()
{
    if (debuggerWindow && debuggerWindow->isVisible())
    {
        debuggerWindow->toggleBreakpointAtCursor();
        return;
    }
    // The debugger is hidden: at PC, as the core's dbg.breakpoint_toggle_pc
    if (!_emulator || RemoteControlGuard::Refuse(this))
        return;
    BreakpointManager* breakpoints = _emulator->GetBreakpointManager();
    Z80State* z80 = _emulator->GetZ80State();
    if (breakpoints == nullptr || z80 == nullptr)
        return;
    const uint16_t pc = z80->pc;
    const QString where = QStringLiteral("#%1").arg(pc, 4, 16, QLatin1Char('0')).toUpper();
    for (const auto& [id, bp] : breakpoints->GetAllBreakpoints())
        if (bp && BreakpointManager::IsUserBreakpoint(*bp) && bp->type == BRK_MEMORY && !bp->isRange &&
            bp->matchType == BRK_MATCH_ADDR && bp->memoryType == BRK_MEM_EXECUTE && bp->z80address == pc)
        {
            breakpoints->RemoveBreakpointByID(id);
            statusBar()->showMessage(tr("Breakpoint at %1 removed").arg(where), 3000);
            return;
        }
    BreakpointSpec spec;
    spec.access = BRK_MEM_EXECUTE;
    spec.address = pc;
    std::string error;
    if (breakpoints->AddBreakpoint(spec, error) == BRK_INVALID)
        statusBar()->showMessage(tr("Breakpoint not set: %1").arg(QString::fromStdString(error)), 5000);
    else
        statusBar()->showMessage(tr("Breakpoint at %1 set").arg(where), 3000);
}

void MainWindow::handleClearAllBreakpoints()
{
    if (!_emulator || RemoteControlGuard::Refuse(this))
        return;
    if (BreakpointManager* breakpoints = _emulator->GetBreakpointManager())
    {
        // The user's breakpoints: the BASIC typer's control points and the debugger adapters' stay with their owners
        breakpoints->ClearUserBreakpoints();
        statusBar()->showMessage(tr("All breakpoints cleared"), 3000);
    }
}

void MainWindow::handleShowBreakpoints()
{
    handleDebuggerToggled(true);
    if (debuggerWindow)
        debuggerWindow->openBreakpoints();
}

void MainWindow::handleShowRegisters()
{
    handleDebuggerToggled(true);
    if (debuggerWindow)
        debuggerWindow->focusRegistersPane();
}

void MainWindow::handleShowMemory()
{
    handleDebuggerToggled(true);
    if (debuggerWindow)
        debuggerWindow->focusMemoryPane();
}

void MainWindow::handleDebuggerToggled(bool visible)
{
    if (debuggerWindow)
    {
        debuggerWindow->setVisible(visible);  // showEvent / hideEvent -> handleDebuggerVisibilityChanged
        if (visible)
        {
            debuggerWindow->raise();
            debuggerWindow->activateWindow();
        }
    }
}

void MainWindow::handleExternalDebuggerRequested(const QString& program)
{
    // Over this window's instance, by its id: the debugger never picks another emulator of the same server
    const std::shared_ptr<Emulator> emulator = activeEmulator();
    QString error;
    if (ExternalDebuggers::Launch(program, emulator ? QString::fromStdString(emulator->GetId()) : QString(), &error))
    {
        // It turns the debug mode on itself (PUT /debugmode) and runs with the emulator's breakpoints: closing the
        // embedded window afterwards must not switch the mode off under it
        _debugInstrumentationByUi = false;
        statusBar()->showMessage(tr("%1 started").arg(program), 3000);
    }
    else
        statusBar()->showMessage(tr("Debugger: %1").arg(error), 5000);
}

void MainWindow::handleDebuggerVisibilityChanged(bool visible)
{
    // Covers the menu toggle, the window's close box and docking-driven hides
    if (_menuManager)
        _menuManager->setDebuggerChecked(visible);

    // Debug features cost speed (debug memory interface on every access, breakpoint
    // dispatch per instruction): only pay for them while the debugger is on screen
    applyDebugInstrumentation(visible);
}

void MainWindow::applyDebugInstrumentation(bool enabled)
{
    if (_emulator)
    {
        if (enabled)
        {
            _emulator->DebugOn();
            _debugInstrumentationByUi = true;
        }
        else if (_debugInstrumentationByUi)
        {
            _emulator->DebugOff();
            _debugInstrumentationByUi = false;
        }
    }
}

void MainWindow::handleLogWindowToggled(bool visible)
{
    if (logWindow)
    {
        logWindow->setVisible(visible);
    }
}

void MainWindow::handleMediaPanelToggled(bool visible)
{
    if (mediaPanelWindow)
        mediaPanelWindow->setVisible(visible);
}

void MainWindow::handleNetworkWindowToggled(bool visible)
{
    if (networkWindow)
        networkWindow->setVisible(visible);
}

void MainWindow::handleNextLayersToggled(bool visible)
{
    if (_nextLayersWindow)
        _nextLayersWindow->setVisible(visible);
}

void MainWindow::handleOsdKeyboardToggled(bool visible)
{
    if (!_osdKeyboardWindow)
        return;
    if (visible && _osdKeyboardWindow->forced() == "steam")
    {
        // Steam's own keyboard types into the focused window: the host keyboard reaches the machine
        if (!QProcess::startDetached(QStringLiteral("steam"), {QStringLiteral("steam://open/keyboard")}) &&
            !QDesktopServices::openUrl(QUrl(QStringLiteral("steam://open/keyboard"))))
            statusBar()->showMessage(tr("Steam's keyboard did not open: is Steam running?"), 5000);
        return;
    }
    _osdKeyboardWindow->setVisible(visible);
}

void MainWindow::installHandheldOverlay()
{
    if (!_screenWrapper || !_osdKeyboardWindow || !_osdKeyboardWindow->overlay())
        return;
    const QPointer<OsdKeyboardWindow> keyboard(_osdKeyboardWindow);
    _screenWrapper->setOverlayPainter([keyboard](QPainter& painter, int width, int height) {
        if (keyboard)
            keyboard->paintOverlay(painter, width, height);
    });
    _screenWrapper->setOverlayPointer([keyboard](QEvent::Type type, const QPointF& at, int width, int height) {
        return keyboard && keyboard->overlayPointer(type, at, width, height);
    });
}

void MainWindow::updateHandheldGrab()
{
    if (!_handheldPad)
        return;
    const bool grabbing = (_handheldMenu && _handheldMenu->IsOpen()) ||
                          (_osdKeyboardWindow && _osdKeyboardWindow->shown());
    if (grabbing == _handheldPad->Grabbing())
        return;
    _handheldPad->SetGrabbing(grabbing);
#ifdef ENABLE_CONTROLLERS
    // What the machine held when the UI took the pads goes up: it will not see their releases
    if (grabbing && _hostControllers)
        _hostControllers->Service().Router().ReleaseHeld();
#endif
}

void MainWindow::handleHandheldVerb(int verbValue)
{
    using Verb = HandheldPad::Verb;
    const auto verb = static_cast<Verb>(verbValue);
    if (verb == Verb::Menu)
    {
        if (_handheldMenu->IsOpen())
            _handheldMenu->Close();
        else
            _handheldMenu->Open();
        updateHandheldGrab();
        return;
    }
    if (_handheldMenu->IsOpen())
    {
        switch (verb)
        {
            case Verb::Up: _handheldMenu->Nav(0, -1); break;
            case Verb::Down: _handheldMenu->Nav(0, 1); break;
            case Verb::Left: _handheldMenu->Nav(-1, 0); break;
            case Verb::Right: _handheldMenu->Nav(1, 0); break;
            case Verb::Accept: _handheldMenu->Accept(); break;
            case Verb::Back: _handheldMenu->Back(); break;
            case Verb::OptionX: _handheldMenu->Option('x'); break;
            case Verb::OptionY: _handheldMenu->Option('y'); break;
            case Verb::Prev: _handheldMenu->Section(-1); break;
            case Verb::Next: _handheldMenu->Section(1); break;
            default: break;
        }
        updateHandheldGrab();
        return;
    }
    const bool keyboard = _osdKeyboardWindow && _osdKeyboardWindow->shown();
    if (verb == Verb::View || (keyboard && verb == Verb::Back))
    {
        _menuManager->setOsdKeyboardChecked(!keyboard);
        handleOsdKeyboardToggled(!keyboard);
        return;
    }
    if (!keyboard)
    {
        // The machine reads the keyboard (the 128K menu, BASIC): the back grips type without the on-screen keyboard
        if (_handheldPad && _handheldPad->Typing())
        {
            switch (verb)
            {
                case Verb::Paddle3: _osdKeyboardWindow->tapMatrixKey(ZXKEY_ENTER); break;
                case Verb::Back: _osdKeyboardWindow->tapMatrixKey(ZXKEY_EXT_DELETE); break;
                case Verb::Paddle1: _handheldMenu->Run("basic.run", QStringLiteral("LOAD \"\"")); break;
                case Verb::Paddle2: _handheldMenu->Run("basic.run", QStringLiteral("RUN \"boot\"")); break;
                default: break;
            }
        }
        return;
    }
    switch (verb)
    {
        case Verb::Up: _osdKeyboardWindow->moveFocus(0, -1); break;
        case Verb::Down: _osdKeyboardWindow->moveFocus(0, 1); break;
        case Verb::Left: _osdKeyboardWindow->moveFocus(-1, 0); break;
        case Verb::Right: _osdKeyboardWindow->moveFocus(1, 0); break;
        case Verb::Accept: _osdKeyboardWindow->tapFocus(); break;
        case Verb::OptionX: _osdKeyboardWindow->tapMatrixKey(ZXKEY_SPACE); break;
        case Verb::OptionY:
        case Verb::Paddle3: _osdKeyboardWindow->tapMatrixKey(ZXKEY_ENTER); break;
        // The back grips type the loaders: R4 LOAD "" (tape), R5 RUN "boot" (TR-DOS)
        case Verb::Paddle1: _handheldMenu->Run("basic.run", QStringLiteral("LOAD \"\"")); break;
        case Verb::Paddle2: _handheldMenu->Run("basic.run", QStringLiteral("RUN \"boot\"")); break;
        default: break;
    }
}

void MainWindow::handleSlotsWindowToggled(bool visible)
{
    if (_slotsWindow)
        _slotsWindow->setVisible(visible);
}

void MainWindow::handleMidiActivityToggled(bool visible)
{
    if (_midiActivityWindow)
        _midiActivityWindow->setVisible(visible);
}

void MainWindow::handleTrafficWindowToggled(bool visible)
{
    if (trafficWindow)
        trafficWindow->setVisible(visible);
}

void MainWindow::placeFt812DebugWindow(bool opening)
{
    // Right of the main window, its chart level with the picture: each bar beside
    // its screen line; the height follows the picture. A window the user dragged
    // away stays where it is until it is opened again
    if (!_ft812DebugWindow || !_ft812DebugWindow->isVisible() || !_screenWrapper || !_dockingManager)
        return;
    if (!opening && !_dockingManager->isDocked(_ft812DebugWindow))
        return;
    const QRect picture = _screenWrapper->pictureGlobalRect();
    if (picture.isEmpty())
        return;
    const int headroom = Ft812LineChart::kLabelHeadroom;
    _ft812DebugWindow->resize(_ft812DebugWindow->width(),
                              picture.height() + headroom + _ft812DebugWindow->HeightAroundChart());
    const int frameTop = picture.top() - headroom - _ft812DebugWindow->ChartTopInFrame();
    _dockingManager->dockAt(_ft812DebugWindow, Qt::RightEdge, frameTop - geometry().top());
}

void MainWindow::handleFt812DebugToggled(bool visible)
{
    if (_ft812DebugWindow)
        _ft812DebugWindow->setVisible(visible && _emulator && Ft812DebugWindow::Offered(_emulator->GetContext()));
}

void MainWindow::releasePanelHolders()
{
    // The panels that keep the machine let go of it: a removed instance is freed by its last holder (BUGS.md #11)
    if (_ttdWidget)
        _ttdWidget->updateState(nullptr);
    if (_toolBarManager)
        _toolBarManager->updateState(nullptr);
#ifdef ENABLE_RECORDING
    if (_recordingWidget)
        _recordingWidget->updateState(nullptr);
#endif
}

void MainWindow::openStressWindows(const QString& list)
{
    const std::vector<std::pair<QString, void (MainWindow::*)(bool)>> windows = {
        {"debugger", &MainWindow::handleDebuggerToggled},     {"ttd", &MainWindow::handleTtdToggled},
        {"media", &MainWindow::handleMediaPanelToggled},       {"network", &MainWindow::handleNetworkWindowToggled},
        {"slots", &MainWindow::handleSlotsWindowToggled},      {"nextlayers", &MainWindow::handleNextLayersToggled},      {"traffic", &MainWindow::handleTrafficWindowToggled},
        {"midi", &MainWindow::handleMidiActivityToggled},      {"tape", &MainWindow::handleTapeManagerToggled},
        {"log", &MainWindow::handleLogWindowToggled},          {"keyboard", &MainWindow::handleOsdKeyboardToggled},
    };
    for (const QString& rawName : list.split(',', Qt::SkipEmptyParts))
    {
        const QString name = rawName.trimmed().toLower();
        bool known = false;
        for (const auto& [windowName, toggle] : windows)
        {
            if (name == "all" || name == windowName)
            {
                (this->*toggle)(true);
                known = true;
            }
        }
        if (!known)
            qWarning() << "UNREAL_QT_STRESS_WINDOWS: unknown window" << name;
    }
}

void MainWindow::handleTapeManagerToggled(bool visible)
{
    if (tapeManagerWindow)
    {
        tapeManagerWindow->setVisible(visible);
    }
}

void MainWindow::handleImportAudioTapeRequested()
{
    // tape-audio-bridge §7.3: audio → tape recognition; "Insert into emulator"
    // rides the same LoadTape path as File → Open Tape
    TapeImportAudioDialog dialog(this);
    connect(&dialog, &TapeImportAudioDialog::insertRequested, this, [this](const QString& path) {
        if (_emulator && RefusedWhileRecording(this, *_emulator, Emulator::MediaChange::LoadTape, 0, path.toStdString()))
            return;
        if (_emulator)
        {
            if (!_emulator->LoadTape(path.toStdString()))
            {
                qWarning() << "Failed to load tape:" << path;
            }
        }
        else
        {
            qWarning() << "Cannot load tape - emulator not running:" << path;
        }
    });
    dialog.exec();
}

void MainWindow::handleIntParametersRequested()
{
    if (!m_binding || !m_binding->emulator())
    {
        qDebug() << "Cannot open INT Parameters dialog: No active emulator instance";
        return;
    }

    // Create new dialog each time (simple one-shot pattern)
    // Dialog will be auto-deleted when closed
    IntParametersDialog* dialog = new IntParametersDialog(m_binding, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);

    // Show the dialog (non-blocking)
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::handleAudioSettingsRequested()
{
    // Toggle: if already open, close it
    if (_audioSettingsWidget)
    {
        _audioSettingsWidget->close();
        return;
    }

    // Open even without an active emulator: the widget shows a status
    // banner and greys out its controls when context is null, which is
    // less confusing than the menu item silently doing nothing
    // Create audio settings widget as a dialog
    _audioSettingsWidget = new AudioSettingsWidget(m_binding ? m_binding->emulatorShared() : nullptr, this);
    _audioSettingsWidget->setAttribute(Qt::WA_DeleteOnClose);
    // The General Sound personality is a slot change (owner decision Q10): the machine restarts with the card
    connect(_audioSettingsWidget, &AudioSettingsWidget::generalSoundCardRequested, this, [this](int kind) {
        if (_emulator && _slotChangeController)
            _slotChangeController->ApplyGeneralSound(_emulator->GetId(), kind, _audioSettingsWidget);
    });
    _audioSettingsWidget->setWindowFlags(Qt::Dialog);
    _audioSettingsWidget->show();
    _audioSettingsWidget->raise();
    _audioSettingsWidget->activateWindow();
}

void MainWindow::handleVideoSyncToggled(bool on)
{
    if (_viewSettingsEnabled)
    {
        _videoSync = on;
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        settings.setValue("View/VideoSync", on);
    }
    if (EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr)  // lifetime-ok: held by _emulator
    {
        ApplyVideoSync(context->config, on);
        _videoSyncApplied = _emulator->GetId();
        refreshFrameSource();
    }
    if (_menuManager)
        _menuManager->setVideoSyncChecked(on);
    if (_videoSyncWindow)
        _videoSyncWindow->setSyncChecked(on);
    schedulePublishWindowDisplay();
}

void MainWindow::handleVideoSyncWindowRequested()
{
    if (!_videoSyncWindow)
    {
        _videoSyncWindow = new VideoSyncWindow(
            [this]() {
                WindowDisplaySettings s;
                if (_screenWrapper)
                    fillPresentSettings(s);
                return s;
            },
            this);
        _videoSyncWindow->setWindowFlags(Qt::Dialog);
        _videoSyncWindow->setAttribute(Qt::WA_DeleteOnClose);
        connect(_videoSyncWindow, &VideoSyncWindow::syncToggled, this, &MainWindow::handleVideoSyncToggled);
    }
    _videoSyncWindow->show();
    _videoSyncWindow->raise();
    _videoSyncWindow->activateWindow();
}

void MainWindow::handleTemporalEffectsRequested()
{
    if (!_screenWrapper)
        return;

    auto* dialog = new TemporalEffectsDialog(
        _screenWrapper, [this]() -> Emulator* { return m_binding ? m_binding->emulator() : nullptr; }, this);
    connect(dialog, &TemporalEffectsDialog::blendingChanged, this, [this](bool enabled) {
        if (_menuManager)
            _menuManager->setTemporalBlendingChecked(enabled);
        schedulePublishWindowDisplay();
    });
    connect(dialog, &TemporalEffectsDialog::settingsChanged, this, &MainWindow::schedulePublishWindowDisplay);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::handleHudSettingsRequested()
{
    auto* dialog = new HudSettingsDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::handleOverscanModeToggled(bool enabled)
{
    if (!m_binding || !m_binding->emulator())
        return;

    auto emulator = m_binding->emulator();
    if (emulator->SetOverscanMode(enabled))
    {
        // Mode changed - update device screen to handle new framebuffer size
        EmulatorContext* context = emulator->GetContext();
        if (context && context->pScreen)
        {
            auto& fb = context->pScreen->GetFramebufferDescriptor();
            _screenWrapper->init(fb, *context->pScreen);

            // init() -> detach() clears the tear-free frame source - re-install it
            Screen* screen = context->pScreen;
            _screenWrapper->setFrameSource(frameSourceFor(screen, context));

            if (enabled)
            {
                // Entering overscan mode - apply default viewport (Symmetric Horizontal)
                emulator->SetDisplayViewport(ViewportPresets::SYMMETRIC_HORIZONTAL);
                _screenWrapper->setDisplayViewport(ViewportPresets::SYMMETRIC_HORIZONTAL);
                _menuManager->resetViewportSelection();
            }
            else
            {
                // Leaving overscan mode - reset viewport to full framebuffer
                DisplayViewport fullViewport = {0, 0, 0, 0};
                emulator->SetDisplayViewport(fullViewport);
                _screenWrapper->clearDisplayViewport();
                _menuManager->resetViewportSelection();
            }
        }
        updateMenuStates();
    }
}

void MainWindow::handleViewportChanged(int presetIndex)
{
    if (!m_binding || !m_binding->emulator())
        return;

    auto emulator = m_binding->emulator();

    // Apply viewport preset
    DisplayViewport viewport;
    switch (presetIndex)
    {
        case 0:  // Full Overscan (384x304)
            viewport = ViewportPresets::FULL_OVERSCAN;
            break;
        case 1:  // Symmetric Horizontal (352x304)
            viewport = ViewportPresets::SYMMETRIC_HORIZONTAL;
            break;
        case 2:  // Standard (352x288)
            viewport = ViewportPresets::STANDARD;
            break;
        case 3:  // Screen Only (256x192)
            viewport = ViewportPresets::SCREEN_ONLY;
            break;
        default:
            viewport = ViewportPresets::FULL_OVERSCAN;
            break;
    }

    emulator->SetDisplayViewport(viewport);

    // Update device screen with new display dimensions
    // The viewport will be applied during rendering
    _screenWrapper->setDisplayViewport(viewport);
}

void MainWindow::handleMachineModelChangeRequested(const QString& modelSpec)
{
    if (!_emulatorManager)
    {
        qWarning() << "handleMachineModelChangeRequested: EmulatorManager not available";
        return;
    }

    // Parse "MODEL:RAM" format
    QStringList parts = modelSpec.split(':');
    if (parts.size() != 2)
    {
        qWarning() << "handleMachineModelChangeRequested: Invalid model spec format:" << modelSpec;
        return;
    }

    std::string modelName = parts[0].toStdString();
    uint32_t ramSize = parts[1].toUInt();
    QString displayName = QString("%1 %2K").arg(parts[0]).arg(ramSize);
    if (const MachineVariant* variant = MachineVariants::Find(modelName))
        displayName = QString::fromUtf8(variant->title);

    // Nothing runs: nothing to destroy and nothing to confirm. The choice waits for Start
    if (!_emulator)
    {
        _pickedModel = modelName;
        _pickedRamKb = ramSize;
        if (_menuManager)
            _menuManager->setCurrentModelKey(modelSpec);
        qInfo() << "Machine chosen for the next start:" << displayName;
        return;
    }

    // Confirm with user
    QMessageBox::StandardButton reply = QMessageBox::question(
        this,
        tr("Switch Machine Model"),
        tr("Switch to %1?\n\nThis will stop and destroy the current emulator instance; its machine state is lost.\n"
           "Disks, tapes and cards go with it, unsaved writes included.").arg(displayName),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No
    );

    auto restoreMenu = [this]() {
        if (_menuManager)
            _menuManager->updateMachineModelSelection(_emulator);
    };
    if (reply != QMessageBox::Yes || !_emulator)
    {
        restoreMenu();  // User cancelled - restore menu selection to current model
        return;
    }

    // Process events to ensure dialog is fully closed before heavy operations
    QApplication::processEvents();

    if (!switchMachineModel(modelName, ramSize))
        restoreMenu();
}

bool MainWindow::playRzxFile(const std::string& file)
{
    auto recording = std::make_shared<rzx::File>();
    std::string error;
    if (!RzxReader::ParseFile(file, *recording, error))
    {
        QMessageBox::warning(this, tr("Play RZX"), QString::fromStdString(error));
        return false;
    }

    // The recording replays only on its own machine: switch first (media follow)
    rzx::RzxSession::StartSnapshot start;
    rzx::PlayResult resolve;
    if (!rzx::RzxSession::ResolveStartSnapshot(*recording, file, {}, start, resolve))
    {
        QMessageBox::warning(this, tr("Play RZX"), QString::fromStdString(resolve.message));
        return false;
    }
    EmulatorContext* runningContext = _emulator ? _emulator->GetContext() : nullptr;
    if (!runningContext)
        return false;  // removed by automation; the queued unbind follows
    const CONFIG& running = runningContext->config;
    if (!rzx::MachineMatches(start.machine, running.mem_model, running.ramsize))
    {
        const TMemModel* target = Config::FindModelByEnum(start.machine.model);
        qInfo() << "RZX recorded on" << QString::fromStdString(szx::DescribeModel(start.machine.model, start.machine.ramKb))
                << "- replacing the running" << QString::fromStdString(szx::DescribeModel(running.mem_model, running.ramsize));
        if (!target || !switchMachineModel(target->ShortName, start.machine.ramKb))
            return false;
    }

    const rzx::PlayResult result = _emulator->PlayRzx(recording, file);
    if (!result.Ok())
    {
        QMessageBox::warning(this, tr("Play RZX"), QString::fromStdString(result.message));
        return false;
    }
    return true;
}

void MainWindow::handleStopRzxRequested()
{
    if (_emulator)
        _emulator->StopRzx();
}

bool MainWindow::switchMachineModel(const std::string& modelName, uint32_t ramSize)
{
    if (!_emulator || !_emulatorManager)
        return false;
    const QString displayName = QString("%1 %2K").arg(QString::fromStdString(modelName)).arg(ramSize);

    // Set flag to prevent notification handler from interfering
    _switchingModel = true;

    qInfo() << "MainWindow::switchMachineModel() - Switching to model:" << displayName;

    // The media follow the switch (ModelSwitch, docs/features/media.md). A
    // medium with unsaved writes the new model has no slot for needs a decision
    ModelSwitchRequest request;
    request.emulatorId = _emulator->GetId();
    request.model = modelName;
    request.ramKb = ramSize;
    request.beforeRelease = [this](Emulator&) { unbindFromEmulator(); };
    ModelSwitchResult switched = ModelSwitch::Run(request);

    if (switched.result.error == MediaError::Dirty)
    {
        QStringList media;
        for (const SlotInfo& info : switched.stranded)
            media << QString("%1: %2 (%3)")
                         .arg(QString::fromStdString(info.descriptor.id), QString::fromStdString(info.source),
                              QString::fromStdString(info.changes));

        QMessageBox box(QMessageBox::Warning, tr("Switch Machine Model"),
                        tr("%1 has no slot for these media, and they have unsaved writes:\n\n%2")
                            .arg(displayName, media.join("\n")),
                        QMessageBox::NoButton, this);
        QPushButton* save = box.addButton(tr("Save"), QMessageBox::AcceptRole);
        QPushButton* discard = box.addButton(tr("Discard"), QMessageBox::DestructiveRole);
        QPushButton* keep = box.addButton(tr("Keep Detached"), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();

        if (box.clickedButton() == save)
            request.stranded = StrandedMedia::Save;
        else if (box.clickedButton() == discard)
            request.stranded = StrandedMedia::Discard;
        else if (box.clickedButton() == keep)
            request.stranded = StrandedMedia::Keep;
        if (request.stranded != StrandedMedia::Refuse)
            switched = ModelSwitch::Run(request);
    }

    if (!switched.result.Ok() || !switched.emulator)
    {
        _switchingModel = false;
        if (switched.result.error != MediaError::Dirty)  // Cancel: nothing to report
        {
            qWarning() << "switchMachineModel: switch to" << displayName << "failed:"
                       << QString::fromStdString(switched.result.message);
            QMessageBox::critical(this, tr("Error"),
                                  tr("Failed to switch to %1:\n%2")
                                      .arg(displayName, QString::fromStdString(switched.result.message)));
        }
        return false;
    }

    std::shared_ptr<Emulator> newEmulator = switched.emulator;

    // Adopt the new emulator (already initialized by ModelSwitch)
    adoptEmulator(newEmulator, EmulatorOrigin::CreatedByGui);
    qDebug() << "handleMachineModelChangeRequested: adoptEmulator completed";

    // Start the new emulator asynchronously (Start() blocks, StartAsync() returns immediately)
    newEmulator->StartAsync();
    qDebug() << "handleMachineModelChangeRequested: StartAsync completed";

    // Note: Menu update happens via adoptEmulator -> setActiveEmulator -> updateMenuStates

    _switchingModel = false;

    // Cards and media that could not follow are worth a word (the cards: ZX-bus slots R-OP-9)
    if (!switched.slotCarry.dropped.empty() || !switched.media.detached.empty() || !switched.media.closed.empty())
    {
        QStringList lines;
        for (const SlotManager::CarryReport::Dropped& card : switched.slotCarry.dropped)
            lines << tr("%1 = %2 not carried: %3")
                         .arg(QString::fromStdString(card.slot), QString::fromStdString(card.card),
                              QString::fromStdString(card.reason));
        for (const std::string& line : switched.media.lines)
            lines << QString::fromStdString(line);
        QMessageBox::information(this, tr("Switch Machine Model"),
                                 tr("Cards and media on %1:\n\n%2").arg(displayName, lines.join("\n")));
    }

    qInfo() << "MainWindow::switchMachineModel() - Successfully switched to model:" << displayName;
    return true;
}

void MainWindow::transferMachineState(const StateTransferRequest& request)
{
    const QString title = tr("Transfer State");
    StateTransferRequest run = request;
    if (!run.to.empty())
    {
        // An open instance: what would move first, the user decides (the check-only mode every surface has)
        StateTransferRequest check = request;
        check.check = true;
        const StateTransferReply checked = StateTransferControl::Execute(check);
        if (!checked.Ok())
        {
            QMessageBox::warning(this, title, StateTransferChoices::ReportText(checked));
            return;
        }
        if (QMessageBox::question(this, title,
                                  tr("%1\n\nThe target's own state is replaced. Transfer?")
                                      .arg(StateTransferChoices::ReportText(checked)),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
    }

    const StateTransferReply reply = StateTransferControl::Execute(run);
    if (!reply.Ok() || !reply.target)
    {
        QMessageBox::warning(this, title, StateTransferChoices::ReportText(reply));
        return;
    }
    QMessageBox box(QMessageBox::Information, title, StateTransferChoices::ReportText(reply), QMessageBox::NoButton, this);
    QPushButton* show = box.addButton(tr("Show It Here"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Close);
    box.exec();
    // This window then shows the target; the machine it showed keeps running headless, as after any adoption
    if (box.clickedButton() == show)
        adoptEmulator(reply.target, EmulatorOrigin::Adopted);
}

#ifdef ENABLE_RECORDING
WindowRecorder* MainWindow::windowRecorder()
{
    if (!_windowRecorder)
    {
        _windowRecorder = new WindowRecorder(_osdKeyboardWindow, this);
        // Every recording UI shows a window recording whichever one (or the WebAPI) started it
        connect(_windowRecorder, &WindowRecorder::stateChanged, this, [this] {
            if (_recordingWidget)
                _recordingWidget->syncWindowRecordingState();
            if (_videoRecordingWidget)
                _videoRecordingWidget->syncWindowRecordingState();
        });
    }
    return _windowRecorder;
}

void MainWindow::handleVideoRecordingRequested()
{
    if (!_recordingWidget)
        return;

    const bool visible = (_menuManager && _menuManager->videoRecordingAction())
        ? _menuManager->videoRecordingAction()->isChecked()
        : !_recordingWidget->isVisibleByUser();

    handleVideoRecordingToggled(visible);
}

void MainWindow::handleVideoRecordingToggled(bool visible)
{
    if (!_recordingWidget)
        return;

    if (_recordingWidget->isVisibleByUser() == visible)
        return;

    _recordingWidget->setVisibleByUser(visible);
}

void MainWindow::openAdvancedRecordingDialog()
{
    if (_videoRecordingWidget)
    {
        _videoRecordingWidget->raise();
        _videoRecordingWidget->activateWindow();
        return;
    }

    _videoRecordingWidget = new VideoRecordingWidget(m_binding ? m_binding->emulatorShared() : nullptr, nullptr);
    _videoRecordingWidget->setWindowRecording(windowRecorder(), [this] { return _screenWrapper; });
    _videoRecordingWidget->setAttribute(Qt::WA_DeleteOnClose);
    _videoRecordingWidget->setWindowFlags(Qt::Tool | Qt::Window);
    connect(_videoRecordingWidget, &QWidget::destroyed, this, [this]() {
        if (_recordingWidget)
            _recordingWidget->reloadSettings();
    });
    _videoRecordingWidget->show();
    _videoRecordingWidget->raise();
    _videoRecordingWidget->activateWindow();
}
#endif

#ifdef ENABLE_RECORDING
void MainWindow::handleQuickRecord(const QString& presetName)
{
    if (!m_binding || !m_binding->emulator())
    {
        qDebug() << "Cannot start Quick Record: No active emulator instance";
        return;
    }
    Emulator& emulator = *m_binding->emulator();

    // The core's preset (capture::RecordingControl, what every plane and cap.record_toggle start); a running
    // recording is stopped first, as the menu always did
    QString folder = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (folder.isEmpty())
        folder = QString::fromStdString(capture::RecordingControl::UserRecordingsFolder());
    QDir().mkpath(folder);
    capture::RecordingControl control(emulator, folder.toStdString());
    const capture::RecordingReply status = control.Execute("status");
    if (const StateNode* recording = status.body.find("recording"); recording != nullptr && recording->b)
        control.Execute("stop");

    const capture::RecordingReply started = control.Execute("start", {{"preset", presetName.toStdString()}});
    if (!started.ok)
    {
        qWarning() << "Quick Record:" << QString::fromStdString(started.message);
        QMessageBox::warning(this, tr("Quick Record"),
                             tr("The recording did not start:\n%1").arg(QString::fromStdString(started.message)));
        return;
    }
    const StateNode* output = started.body.find("output");
    qDebug() << "Quick Record: recording with preset" << presetName << "to"
             << (output != nullptr ? QString::fromStdString(output->s) : QString());
}
#endif

void MainWindow::updateMenuStates()
{
    if (_menuManager)
    {
        // Menu will query emulator directly - no state duplication!
        _menuManager->updateMenuStates(_emulator);
    }
    // The FT812 Debug window exists only for a machine with the VDAC2 card
    if (_ft812DebugWindow && _ft812DebugWindow->isVisible() &&
        !(_emulator && Ft812DebugWindow::Offered(_emulator->GetContext())))
        _ft812DebugWindow->hide();
    if (_toolBarManager)
    {
        // Toolbar mirrors the same emulator state (after menus, so viewport enablement is current)
        _toolBarManager->updateState(_emulator);
    }
    if (_statusBarManager)
    {
        _statusBarManager->setActiveEmulator(_emulator);
    }
    // Last: the lock covers what the refresh above enabled
    if (_remoteControl)
        _remoteControl->setEmulator(_emulator);
}

void MainWindow::handleStatusBarToggled(bool visible)
{
    if (_statusBarManager)
    {
        _statusBarManager->setVisibleByUser(visible);
        _statusBarManager->saveSettings();
    }
}

void MainWindow::handleHudOverlayToggled(bool visible)
{
    _hudOverlayVisible = visible;  // Remember for session (not persisted across restarts)

    if (_emulator && _emulator->GetFeatureManager())
    {
        _emulator->GetFeatureManager()->setFeature(Features::kHud, visible);
    }
    if (_hudWrapper)
    {
        _hudWrapper->setVisible(visible);
    }
}

void MainWindow::handleGpuAccelerationToggled(bool enabled)
{
    // Check if GPU is available when trying to enable
    if (enabled && !DeviceScreenWrapper::isGPUAvailable())
    {
        _menuManager->setGpuAccelerationChecked(false);
        return;
    }
    _gpuWanted = enabled;
    rebuildScreen(enabled, false);
}

void MainWindow::rebuildScreen(bool enabled, bool force)
{
    if (!force && enabled == _screenWrapper->isGPUAccelerated())
        return;

    // Close dialogs that hold raw pointers to _screenWrapper
    for (auto* dialog : findChildren<TemporalEffectsDialog*>())
        dialog->close();

    QFrame* contentFrame = ui->contentFrame;

    // Save current state
    bool hudVisible = _hudWrapper ? _hudWrapper->isVisible() : false;
    bool crtEnabled = _screenWrapper->crtEffectsEnabled();
    CRTProfileParams crtParams = _screenWrapper->crtParams();
    const QString crtShader = _screenWrapper->customShader();
    bool hasViewport = _screenWrapper->hasViewport();
    DisplayViewport savedViewport = _screenWrapper->displayViewport();
    const PictureView::Mode savedPictureView = _screenWrapper->pictureView();
    bool temporalEnabled = _screenWrapper->temporalBlendingEnabled();
    int temporalHistorySize = _screenWrapper->temporalHistorySize();
    int temporalWeightMode = _screenWrapper->temporalWeightMode();
    const float temporalDecay = _screenWrapper->temporalDecay();
    const std::map<QString, float> presetValues = _screenWrapper->presetOverrides();

    // Detach from emulator before destroying
    _screenWrapper->detach();

    // Destroy old wrappers
    delete _hudWrapper;
    _hudWrapper = nullptr;
    delete _screenWrapper;
    _screenWrapper = nullptr;

    // Create new wrappers with desired mode
    _screenWrapper = new DeviceScreenWrapper(contentFrame, enabled);
    _screenWrapper->setIntegerScale(_integerScale);
    registerWindowView();
    connect(_screenWrapper, &DeviceScreenWrapper::refreshed, this, [this]() {
        if (_ft812DebugWindow && _ft812DebugWindow->isVisible())
            _ft812DebugWindow->refresh();
    });
    if (_toolBarManager)
        _toolBarManager->setMouseCapture(_screenWrapper->mouseCapture());  // the gate carries over
    _hudWrapper = new HudOverlayWrapper(_screenWrapper->widget(), _screenWrapper->isGPUAccelerated());
    _screenWrapper->setHudOverlay(_hudWrapper->softwareOverlay());
    installHandheldOverlay();

    // Re-establish drag/drop connections for the new wrapper
    connectScreenDrops();

    // Restore state
    _hudWrapper->setVisible(hudVisible);
    _hudWrapper->setModel(_hudModel);

    // Restore CRT effects (works for both GPU and software modes): the profile even when CRT is off, so switching it
    // on again shows the chosen one. A custom shader needs the GPU: the software screen shows its base profile
    _screenWrapper->setCRTProfile(crtParams);
    if (!crtShader.isEmpty())
        _screenWrapper->loadCustomShader(crtShader);
    _screenWrapper->setPresetOverrides(presetValues);  // the preset's values set (none: nothing)
    _screenWrapper->setCRTEffectsEnabled(crtEnabled);

    // Re-attach to emulator if one is running
    if (_emulator)
    {
        auto* context = _emulator->GetContext();
        if (context && context->pScreen)
        {
            Screen* screen = context->pScreen;
            auto& fb = screen->GetFramebufferDescriptor();
            _screenWrapper->init(fb, *context->pScreen);

            _screenWrapper->setFrameSource(frameSourceFor(screen, context));
        }
        _screenWrapper->setEmulator(_emulator);
    }

    _screenWrapper->setPictureView(savedPictureView);

    // Restore viewport state
    if (hasViewport)
        _screenWrapper->setDisplayViewport(savedViewport);
    else
        _screenWrapper->clearDisplayViewport();

    // Restore temporal blending state
    _screenWrapper->setTemporalBlendingEnabled(temporalEnabled);
    _screenWrapper->setTemporalDecay(temporalDecay);
    _screenWrapper->setTemporalHistorySize(temporalHistorySize);
    _screenWrapper->setTemporalWeightMode(temporalWeightMode);

    // Update menu state
    _menuManager->setGpuAccelerationChecked(_screenWrapper->isGPUAccelerated());
#ifdef ENABLE_RECORDING
    UiGpuAcceleration() = _screenWrapper->isGPUAccelerated();  // recording follows View > GPU acceleration
#endif
    _menuManager->setCrtEffectsEnabled(true);
    _menuManager->setCrtEffectsChecked(_screenWrapper->crtEffectsEnabled());
    _menuManager->setCustomShadersEnabled(_screenWrapper->isGPUAccelerated());
    if (_screenWrapper->customShader().isEmpty())
        _menuManager->setCrtProfile(crtProfileIndex(_screenWrapper->crtProfile()));

    // Show, resize and center the new widget
    _screenWrapper->widget()->show();
    _screenWrapper->fitToParent();

    // Sync HUD geometry with screen
    if (_hudWrapper)
    {
        _hudWrapper->syncGeometryWithParent();
    }

    qInfo() << "Switched to" << (_screenWrapper->isGPUAccelerated() ? "GPU" : "software") << "rendering";
}

void MainWindow::handleCrtEffectsToggled(bool enabled)
{
    if (_screenWrapper)
    {
        _screenWrapper->setCRTEffectsEnabled(enabled);
    }
}

void MainWindow::handleCrtProfileChanged(int profileIndex)
{
    if (!_screenWrapper)
        return;

    auto profiles = CRTProfileParams::AllProfiles();
    if (profileIndex >= 0 && profileIndex < static_cast<int>(profiles.size()))
    {
        CRTProfile profile = profiles[profileIndex];
        _screenWrapper->setCRTProfile(profile);
        _menuManager->setCrtEffectsChecked(profile != CRTProfile::None);
    }
}

void MainWindow::handleCrtShaderChanged(const QString& name)
{
    if (!_screenWrapper)
        return;
    // A custom shader takes the current profile's parameters as its uniforms, Basic's when there is none
    CRTProfileParams params = _screenWrapper->crtParams();
    if (params.profile == CRTProfile::None)
        params = CRTProfileParams::Basic();
    if (!_screenWrapper->isGPUAccelerated())
    {
        _menuManager->setCrtProfile(crtProfileIndex(_screenWrapper->crtProfile()));
        return;
    }
    _screenWrapper->setCRTProfile(params);
    if (!_screenWrapper->loadCustomShader(name))
    {
        qWarning() << "Custom CRT shader" << name << "not loaded";
        _menuManager->setCrtProfile(crtProfileIndex(params.profile));
    }
    _screenWrapper->setCRTEffectsEnabled(true);
    _menuManager->setCrtEffectsChecked(true);
}

int MainWindow::crtProfileIndex(CRTProfile profile)
{
    const std::vector<CRTProfile> profiles = CRTProfileParams::AllProfiles();
    for (int index = 0; index < static_cast<int>(profiles.size()); ++index)
    {
        if (profiles[index] == profile)
            return index;
    }
    return 0;
}

void MainWindow::handleTemporalBlendingToggled(bool enabled)
{
    if (_screenWrapper)
    {
        _screenWrapper->setTemporalBlendingEnabled(enabled);
    }
    // One temporal effect at a time: blending a de-flickered picture again smears it
    EmulatorContext* context = enabled && m_binding && m_binding->emulator() ? m_binding->emulator()->GetContext() : nullptr;
    if (context && context->pScreen)
    {
        context->pScreen->SetTemporalAlgorithm("");
    }
}

void MainWindow::handleScaleRequested(int scale)
{
    _userResizedWindow = false;  // a whole scale asked for: the window follows the picture again
    // Leave full screen / maximized first. The platform puts the normal geometry back after that on its own time
    // (Windows and Linux: a timer of 50-150 ms, macOS: its animation), which overwrote a fit made now - the scale had no
    // effect. The fit waits for that restore (applyPendingScale), a fallback timer for a platform with none
    if (isFullScreen() || isMaximized())
    {
        _pendingScale = scale;
        if (isFullScreen())
            handleFullScreenShortcut();
        if (isMaximized())
            showNormal();
        QPointer<MainWindow> guard(this);
        QTimer::singleShot(kPendingScaleFallbackMs, this, [guard]() {
            if (guard)
                guard->applyPendingScale();
        });
        return;
    }
    _pendingScale = 0;
    fitWindowToScreen(scale);
}

void MainWindow::applyPendingScale()
{
    const int scale = std::exchange(_pendingScale, 0);
    if (scale <= 0 || isFullScreen() || isMaximized())  // full screen / maximized again before the restore: dropped
        return;
    fitWindowToScreen(scale);
}

void MainWindow::handleScreenshotRequested()
{
    if (!_screenWrapper)
        return;

    const QImage frame = _screenWrapper->grabFramebuffer();
    if (frame.isNull())
    {
        statusBar()->showMessage(tr("Screenshot: no emulator screen to capture"), 3000);
        return;
    }

    // Copy to clipboard as PNG
    QGuiApplication::clipboard()->setImage(frame);
    statusBar()->showMessage(tr("Screenshot copied to clipboard"), 3000);
}

/// Save the whole presented frame (border included) to a PNG or GIF file: the core Screenshotter, the same
/// picture the automation surfaces return for area=full
void MainWindow::handleSaveScreenshotRequested()
{
    const std::shared_ptr<Emulator> emulator = activeEmulator();
    EmulatorContext* context = emulator ? emulator->GetContext() : nullptr;
    if (!context || !context->pScreen)
    {
        statusBar()->showMessage(tr("Screenshot: no emulator screen to capture"), 3000);
        return;
    }

    const QString suggested = QDir(_lastDirectory.isEmpty() ? QDir::homePath() : _lastDirectory).filePath("screenshot.png");
    QString filePath = QFileDialog::getSaveFileName(this, tr("Save Screenshot"), suggested,
                                                    tr("PNG image (*.png);;GIF image, 256 colors (*.gif)"));
    if (filePath.isEmpty())
        return;

    ScreenshotOptions options;  // the whole frame
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    if (suffix == "gif")
        options.format = ScreenshotFormat::Gif;
    else if (suffix.isEmpty())
        filePath += ".png";
    options.saveTo = filePath.toStdString();

    const ScreenshotResult shot = Screenshotter::TakeFrom(*context->pScreen, options);
    if (!shot.ok)
    {
        statusBar()->showMessage(tr("Screenshot failed: %1").arg(QString::fromStdString(shot.errorMessage)), 5000);
        return;
    }
    _lastDirectory = QFileInfo(filePath).absolutePath();
    statusBar()->showMessage(tr("Screenshot saved to %1 (%2x%3)").arg(filePath).arg(shot.width).arg(shot.height), 5000);
}

void MainWindow::handleToolBarToggled(bool visible)
{
    if (_toolBarManager)
    {
        _toolBarManager->setVisibleByUser(visible);
        _toolBarManager->saveSettings();
    }
}

void MainWindow::handleStartOrResumeRequested()
{
    // Toolbar "Start" behaves like the new-gui transport: start when idle, resume when paused
    if (_emulator == nullptr)
    {
        handleStartEmulator();
    }
    else if (_emulator->IsPaused())
    {
        handleResumeEmulator();
    }
    updateMenuStates();
}

void MainWindow::handleRestartRequested()
{
    if (_emulator)
    {
        resetEmulator();
    }
    else
    {
        handleStartEmulator();
    }
}


// endregion </Menu action handlers>

// region <Message handlers>

void MainWindow::handleEmulatorStateChanged(int id, Message* message)
{
    Q_UNUSED(id);

    // NOTE: State change events are broadcast globally by all emulators
    // We must verify the state change is from OUR adopted emulator before reacting

    // Update UI state to reflect emulator state changes (only if we have an emulator)
    if (_emulator)
    {
        QMetaObject::invokeMethod(this, "updateMenuStates", Qt::QueuedConnection);
    }

    // If emulator stopped, detach screen and clear reference
    if (message && message->obj && _emulator)
    {
        SimpleNumberPayload* payload = dynamic_cast<SimpleNumberPayload*>(message->obj);
        if (payload)
        {
            EmulatorStateEnum newState = static_cast<EmulatorStateEnum>(payload->_payloadNumber);

            // Verify this state change is from OUR emulator by checking its actual state
            // (since messages don't carry emulator ID, we can't tell which emulator it's from)
            if (_emulator->GetState() == newState)
            {
                // Note: DebuggerWindow receives state via EmulatorBinding signals
                // No need to manually notify here
            }

            if (newState == StateStopped && _emulator->GetState() == StateStopped)
            {
                // Confirmed: OUR emulator stopped externally
                std::string stoppedId = _emulator->GetId();
                qDebug() << "MainWindow::handleEmulatorStateChanged - Emulator" << QString::fromStdString(stoppedId)
                         << "stopped externally";

                // Use canonical release flow on main thread
                QMetaObject::invokeMethod(
                    this,
                    [this]() {
                        if (_emulator)
                        {
                            releaseEmulator();
                        }

                        // Try to adopt another running emulator
                        tryAdoptRemainingEmulator();
                    },
                    Qt::QueuedConnection);
            }
        }
    }
}

void MainWindow::handleEmulatorInstanceDestroyed(int id, Message* message)
{
    Q_UNUSED(id);

    // Handle emulator instance destruction (from CLI, WebAPI, or external sources)
    if (message && message->obj)
    {
        SimpleTextPayload* payload = dynamic_cast<SimpleTextPayload*>(message->obj);
        if (payload)
        {
            std::string destroyedId = payload->_payloadText;

            // Remember the removal for adoptions still queued for this instance,
            // and check under the same lock whether the UI has adopted it: an
            // adoption in flight either sees the id here (and backs out itself)
            // or has committed _adoptedEmulatorId before this check (see
            // adoptEmulator()). _emulator belongs to the UI thread - not read here
            bool wasOurEmulator = false;
            {
                std::lock_guard<std::mutex> lock(_destroyedEmulatorIdsMutex);
                _destroyedEmulatorIds.insert(destroyedId);
                wasOurEmulator = (_adoptedEmulatorId == destroyedId);
            }

            if (wasOurEmulator)
            {
                qDebug() << "MainWindow::handleEmulatorInstanceDestroyed - Our emulator"
                         << QString::fromStdString(destroyedId) << "destroyed externally";

                // Cut the paint path's raw Screen*/EmulatorContext* captures NOW:
                // we are on the MessageCenter worker, still inside the pre-free
                // drain window of EmulatorManager::RemoveEmulator, so this lands
                // strictly before the context is deleted. The queued unbind below
                // finishes the remaining UI teardown.
                _screenWrapper->clearFrameSource();

                // Use canonical release flow on main thread
                // Note: releaseEmulator() will call RemoveEmulator but emulator may already be gone
                // from manager - that's OK, the cleanup is still needed for our UI bindings
                QMetaObject::invokeMethod(
                    this,
                    [this, destroyedId]() {
                        // Double-check _emulator still exists and matches
                        if (!_emulator || _emulator->GetId() != destroyedId)
                        {
                            qDebug() << "MainWindow: Emulator" << QString::fromStdString(destroyedId)
                                     << "already cleaned up by UI";
                            return;
                        }

                        // Use canonical release (unbinds, clears pointers)
                        // Note: Don't call RemoveEmulator since it's already being destroyed
                        // Just do the UI cleanup portion
                        if (m_binding)
                        {
                            m_binding->unbind();
                        }

                        if (_menuManager)
                        {
                            _menuManager->setActiveEmulator(nullptr);
                        }

                        if (debuggerWindow)
                        {
                            debuggerWindow->setEmulator(nullptr);
                        }
                        releasePanelHolders();

                        _screenWrapper->detach();

                        // Clear context from audio/video settings widgets
                        if (_audioSettingsWidget)
                        {
                            _audioSettingsWidget->setEmulator(nullptr);
                        }
#ifdef ENABLE_RECORDING
                        if (_videoRecordingWidget)
                        {
                            _videoRecordingWidget->setEmulator(nullptr);
                        }
#endif

                        unsubscribeFromPerEmulatorEvents();
                        // Note: Don't call _emulator->ClearAudioCallback() - emulator is already being destroyed
                        _emulator = nullptr;
                        setAdoptedEmulatorId({});

                        updateMenuStates();

                        qDebug() << "MainWindow: Emulator" << QString::fromStdString(destroyedId) << "unbound from UI";

                        // Try to adopt another running emulator
                        tryAdoptRemainingEmulator();
                    },
                    Qt::QueuedConnection);
            }
        }
    }
}

void MainWindow::handleEmulatorInstanceCreated(int id, Message* message)
{
    Q_UNUSED(id);

    // Handle emulator instance creation
    if (message && message->obj)
    {
        SimpleTextPayload* payload = dynamic_cast<SimpleTextPayload*>(message->obj);
        if (payload)
        {
            std::string createdId = payload->_payloadText;

            qDebug() << "MainWindow: Detected new emulator instance" << QString::fromStdString(createdId);

            // Skip if we're in the middle of a model switch (handleMachineModelChangeRequested handles adoption)
            if (_switchingModel)
            {
                qDebug() << "MainWindow: Model switch in progress, skipping auto-adoption";
                return;
            }

            // _emulator belongs to the UI thread (this runs on the MessageCenter
            // worker): decide there. tryAdoptRemainingEmulator() adopts only
            // while the UI has no instance - a new one otherwise stays headless
            QMetaObject::invokeMethod(this, "tryAdoptRemainingEmulator", Qt::QueuedConnection);
        }
    }
}
void MainWindow::handleAnyEmulatorStarted(int id, Message* message)
{
    Q_UNUSED(id);

    // Every instance's state changes come here (MessageCenter worker thread); only a start matters, and only while
    // the window shows no instance: decided on the UI thread, which owns _emulator
    auto* payload = message ? dynamic_cast<SimpleNumberPayload*>(message->obj) : nullptr;
    if (!payload || static_cast<EmulatorStateEnum>(payload->_payloadNumber) != StateRun)
        return;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            if (!_emulator && !_switchingModel)
                tryAdoptRemainingEmulator();
        },
        Qt::QueuedConnection);
}

void MainWindow::handleEmulatorSelectionChanged(int id, Message* message)
{
    Q_UNUSED(id);

    // Handle emulator selection change from CLI or other sources
    // This may be called from MessageCenter background thread, so marshal to main thread
    if (message && message->obj)
    {
        EmulatorSelectionPayload* payload = dynamic_cast<EmulatorSelectionPayload*>(message->obj);

        if (payload)
        {
            // Use cross-platform UUID class's toString() method
            std::string newId = payload->newEmulatorId.toString();

            // Skip if selection was cleared (nil UUID)
            if (newId.empty() || newId == "00000000-0000-0000-0000-000000000000")
            {
                qDebug() << "MainWindow: Selection cleared (nil UUID), ignoring";
                return;
            }

            qDebug() << "MainWindow: Selection changed to" << QString::fromStdString(newId);

            // Get the newly selected emulator
            auto newEmulator = _emulatorManager->GetEmulator(newId);
            if (newEmulator)
            {
                // Use canonical adoption flow on main thread (it ignores the
                // instance already adopted and refuses one removed meanwhile).
                // This handles: release old emulator, bind(), setEmulator(), etc.
                // _emulator belongs to the UI thread: not read here
                QMetaObject::invokeMethod(
                    this,
                    [this, newEmulator]() {
                        adoptEmulator(newEmulator, EmulatorOrigin::Adopted);
                        qDebug() << "MainWindow: Adopted emulator from CLI selection"
                                 << QString::fromStdString(newEmulator->GetId());
                    },
                    Qt::QueuedConnection);
            }
            else
            {
                qWarning() << "MainWindow: Could not find emulator with ID" << QString::fromStdString(newId);
            }
        }
    }
    else
    {
        qWarning() << "[DEBUG] MainWindow::handleEmulatorSelectionChanged - Invalid message or payload!";
    }
}

// endregion </Message handlers>

// endregion </Slots>

// region <Helper methods>

void MainWindow::saveLastDirectory(const QString& path)
{
    if (path.isEmpty())
        return;

    QFileInfo fileInfo(path);
    QString dirPath;

    if (fileInfo.isFile())
        dirPath = fileInfo.absolutePath();
    else if (fileInfo.isDir())
        dirPath = path;
    else
        return;

    // Only update if it's different
    if (_lastDirectory != dirPath)
    {
        _lastDirectory = dirPath;

        // Save to settings with explicit organization and application name
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        settings.setValue("LastFileDirectory", _lastDirectory);
        settings.sync();  // Force immediate write to disk

        qDebug() << "Saved last directory to settings:" << _lastDirectory;
    }
}

void MainWindow::startGuiControl(int tcpPort, const QString& tcpBind)
{
    guicontrol::HostOptions options;
    options.program = QStringLiteral("unreal-qt");
    options.version = QCoreApplication::applicationVersion();
    options.FromEnvironment();
    if (tcpPort >= 0)
        options.tcpPort = tcpPort;
    if (!tcpBind.isEmpty())
        options.tcpBind = tcpBind;
    // The WebAPI this process serves: where a client crosses from a window to its machine (design §4.6)
    options.endpoints = []() {
        QJsonArray endpoints;
#ifdef ENABLE_AUTOMATION
        if (const int port = Automation::GetInstance().GetWebAPIPort(); port > 0)
            endpoints.append(QStringLiteral("http://127.0.0.1:%1").arg(port));
#endif
        return endpoints;
    };
    _guiHost = std::make_unique<guicontrol::Host>(std::move(options));
    QString error;
    if (!_guiHost->Start(&error))
    {
        qWarning().noquote() << "GUI control: not started:" << error;
        _guiHost.reset();
        return;
    }
    static const bool declared = (DeclareUnrealQtInterface(), true);
    (void)declared;
#ifdef ENABLE_AUTOMATION
    // The plane's methods on the core's WebAPI port and MCP (design §4.10): before the automation starts (300 ms
    // after the window), the MCP tools are made from the catalogue then
    auto methods = std::make_shared<GuiMethods>();
    methods->catalogueJson = guicontrol::corebridge::CatalogueJson;
    methods->call = guicontrol::corebridge::Call;
    GuiPlane::Set(std::move(methods));
#endif
    const auto webApi = []() {
#ifdef ENABLE_AUTOMATION
        if (const int port = Automation::GetInstance().GetWebAPIPort(); port > 0)
            return QStringLiteral("http://127.0.0.1:%1").arg(port);
#endif
        return QString();
    };
    new guicontrol::WindowBinding(*_guiHost, this, QStringLiteral("main"));
    // The main screen: View > Scale and full screen, the machine it shows
    guicontrol::ScreenBinding::Hooks screenHooks;
    screenHooks.nativeSize = [this] { return pictureNativeSize(); };
    screenHooks.zoom = [this](int factor) {
        handleScaleRequested(factor);
        return QString();
    };
    screenHooks.fullscreen = [this](bool on) { setFullScreen(on); };
    screenHooks.instance = [this, webApi]() {
        Emulator* emulator = m_binding ? m_binding->emulator() : nullptr;
        if (emulator == nullptr)
            return QJsonObject();
        return QJsonObject{{"endpoint", webApi()}, {"id", QString::fromStdString(emulator->GetId())}};
    };
    QPointer<guicontrol::ScreenBinding> screenControl =
        new guicontrol::ScreenBinding(*_guiHost, this, ui->contentFrame, QStringLiteral("main"),
                                      QStringLiteral("screen"), std::move(screenHooks));
    if (m_binding)
    {
        connect(m_binding, &EmulatorBinding::bound, screenControl, &guicontrol::ScreenBinding::Publish);
        connect(m_binding, &EmulatorBinding::unbound, screenControl, &guicontrol::ScreenBinding::Publish);
    }
    QPointer<DebuggerControl> debuggerControl;
    if (debuggerWindow != nullptr)
    {
        new guicontrol::WindowBinding(*_guiHost, debuggerWindow, QStringLiteral("debugger"));
        DebuggerControl::Hooks hooks;
        hooks.showDebugger = [this] { handleDebuggerToggled(true); };
        hooks.endpoint = webApi;
        debuggerControl = new DebuggerControl(*_guiHost, debuggerWindow, m_binding, std::move(hooks));
    }
    ProgramControl::Hooks programHooks;
    programHooks.keyboardShown = [this] { return _osdKeyboardWindow != nullptr && _osdKeyboardWindow->shown(); };
    programHooks.showKeyboard = [this](bool on) { handleOsdKeyboardToggled(on); };
    programHooks.keyboardNav = [this](int dx, int dy) {
        if (_osdKeyboardWindow)
            _osdKeyboardWindow->moveFocus(dx, dy);
    };
    programHooks.keyboardTap = [this] { return _osdKeyboardWindow != nullptr && _osdKeyboardWindow->tapFocus(); };
    programHooks.forceKeyboard = [this](const std::string& id) {
        std::string error;
        if (_osdKeyboardWindow == nullptr)
            return tr("the on-screen keyboard is not available");
        return _osdKeyboardWindow->setForced(id, error) ? QString() : QString::fromStdString(error);
    };
    programHooks.keyboardState = [this] {
        if (_osdKeyboardWindow == nullptr)
            return QJsonObject{};
        return QJsonObject{{"shown", _osdKeyboardWindow->shown()},
                           {"picture", QString::fromStdString(_osdKeyboardWindow->picture().id)},
                           {"focus", QString::fromStdString(_osdKeyboardWindow->focusKey())},
                           {"forced", QString::fromStdString(_osdKeyboardWindow->forced())}};
    };
    programHooks.showControllers = [this] {
        _controllersDialog->show();
        _controllersDialog->raise();
        _controllersDialog->activateWindow();
    };
    programHooks.showTtdBranches = [this] {
        handleTtdToggled(true);
        _ttdWidget->showBranches();
    };
    programHooks.learn = [this](const std::string& device) {
        _controllersDialog->show();
        _controllersDialog->raise();
        return _controllersDialog->openLearnWizard(device);
    };
    new ProgramControl(*_guiHost, std::move(programHooks), this);
    RegisterHandheldControl(*_guiHost, _handheldMenu);
    // The controller bindings of GUI commands go to this host in process (design §4.7)
    if (_guiActions)
        _guiActions->SetGuiHost(_guiHost.get());

#ifdef ENABLE_AUTOMATION
    // The WebAPI comes up on its own thread: the discovery file and the views name it once it listens (up to 15 s)
    auto* poll = new QTimer(this);
    auto tries = std::make_shared<int>(0);
    connect(poll, &QTimer::timeout, this, [this, poll, tries, debuggerControl, screenControl]() {
        if (Automation::GetInstance().GetWebAPIPort() > 0 || ++*tries >= 60)
        {
            if (_guiHost)
                _guiHost->RefreshDiscovery();
            if (debuggerControl)
                debuggerControl->PublishInstance();
            if (screenControl)
                screenControl->Publish();
            poll->deleteLater();
        }
    });
    poll->start(250);
#endif
}

void MainWindow::cleanupAutomation()
{
#ifdef ENABLE_AUTOMATION
    if (_automation)
    {
        GuiPlane::Set(nullptr);  // no /api/v1/gui call reaches the windows from here on
        _automation->stop();
        qDebug() << "Automation cleanup complete";
        // Note: Singleton handles its own lifetime
    }
#endif
}

void MainWindow::unsubscribeFromMessageBus()
{
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    Observer* observerInstance = static_cast<Observer*>(this);

    ObserverCallbackMethod screenRefreshCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleMessageScreenRefresh);
    messageCenter.RemoveObserver(NC_VIDEO_FRAME_REFRESH, observerInstance, screenRefreshCallback);

    ObserverCallbackMethod stateCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorStateChanged);
    messageCenter.RemoveObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, stateCallback);

    ObserverCallbackMethod destroyCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorInstanceDestroyed);
    messageCenter.RemoveObserver(NC_EMULATOR_INSTANCE_DESTROYED, observerInstance, destroyCallback);

    ObserverCallbackMethod createCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorInstanceCreated);
    messageCenter.RemoveObserver(NC_EMULATOR_INSTANCE_CREATED, observerInstance, createCallback);

    ObserverCallbackMethod selectionCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorSelectionChanged);
    messageCenter.RemoveObserver(NC_EMULATOR_SELECTION_CHANGED, observerInstance, selectionCallback);

    ObserverCallbackMethod startedCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleAnyEmulatorStarted);
    messageCenter.RemoveObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, startedCallback);

    ObserverCallbackMethod runControlCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleRunControlChanged);
    messageCenter.RemoveObserver(NC_RUN_CONTROL_CHANGED, observerInstance, runControlCallback);

    ObserverCallbackMethod featureCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleFeatureChanged);
    messageCenter.RemoveObserver(NC_FEATURE_CHANGED, observerInstance, featureCallback);
}

void MainWindow::handleRunControlChanged(int id, Message* message)
{
    Q_UNUSED(id);
    if (_remoteControl)
        QMetaObject::invokeMethod(_remoteControl, "refresh", Qt::QueuedConnection);
    // A companion took control back (companion clients): the user did it from another device - say so
    auto* payload = message ? dynamic_cast<RunControlChangedPayload*>(message->obj) : nullptr;
    if (!payload || payload->event != "revoked" || payload->by.rfind("companion", 0) != 0)
        return;
    const QString by = QString::fromStdString(payload->by);
    const QString from = QString::fromStdString(payload->client.empty() ? payload->surfaceLabel : payload->client);
    QMetaObject::invokeMethod(
        this,
        [this, by, from]() {
            if (statusBar())
                statusBar()->showMessage(tr("Control taken back from %1 by %2").arg(from, by), 10000);
            if (!_hudModel)
                return;
            HudToastRequest toast;
            toast.title = tr("Control taken back").toStdString();
            toast.icon = "remote";
            toast.body = tr("%1 took control back from %2").arg(by, from).toStdString();
            toast.dedupKey = "remote-control";
            _hudModel->notify(toast);
        },
        Qt::QueuedConnection);
}

void MainWindow::updateRemoteControlUi()
{
    if (!_remoteControl)
        return;
    const bool active = _remoteControl->active();
    // A client starts: one toast says who and from where. One that connects for each command (a CLI script, an agent's
    // tool calls: a new port every time) stays the same client while the bar shows it: told once, by its name and host
    // (the bar's line), not by the port
    const QString who = _remoteControl->who();
    const QString client = _remoteControl->brief();
    if (active && client != _remoteControlAnnounced && _hudModel)
    {
        HudToastRequest toast;
        toast.title = tr("Remote control").toStdString();
        toast.body = (_remoteControl->implicit()
                          ? tr("%1 drives it without taking control. Take control back from the toolbar")
                          : tr("%1 controls the emulator. Take control back from the toolbar"))
                         .arg(who)
                         .toStdString();
        toast.icon = "remote";
        toast.dedupKey = "remote-control";
        _hudModel->notify(toast);
    }
    if (active)
        _remoteControlAnnounced = client;
    if (_toolBarManager)
        _toolBarManager->setRemoteControl(active, _remoteControl->brief(), _remoteControl->describe(),
                                          _remoteControl->hasCooldowns(), _remoteControl->sinceMs());
    // The HUD shows the session whatever the user's HUD setting: turned off, it shows only the session (its
    // indicator and toasts), a few seconds past the end so the take-back toast is seen; turned on, everything as set
    // plus the session
    if (active && !_hudOverlayVisible && _hudWrapper)
    {
        _hudShownForRemoteControl = true;
        _hudWrapper->setVisible(true);
    }
    else if (!active && _hudShownForRemoteControl)
    {
        _hudShownForRemoteControl = false;
        QTimer::singleShot(6000, this, [this]() {
            if (_remoteControl && _remoteControl->active())
                return;
            if (_hudWrapper)
                _hudWrapper->setVisible(_hudOverlayVisible);
        });
    }
    if (_hudModel)
    {
        if (active)
        {
            // One of the HUD's own indicators: the antenna and the client's name (where from: the toast, the toolbar)
            _hudModel->setIndicator("remote", HudState::Active, _remoteControl->name().toStdString(), {}, "remote");
        }
        else
            _hudModel->clearIndicator("remote");
    }
    // A captured mouse goes back to the user: the machine takes nothing from the GUI meanwhile
    if (active && _screenWrapper && _screenWrapper->mouseCapture() && _screenWrapper->mouseCapture()->isCaptured())
        _screenWrapper->mouseCapture()->release();
}

void MainWindow::subscribeToPerEmulatorEvents()
{
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    Observer* observerInstance = static_cast<Observer*>(this);

    ObserverCallbackMethod screenRefreshCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleMessageScreenRefresh);
    messageCenter.AddObserver(NC_VIDEO_FRAME_REFRESH, observerInstance, screenRefreshCallback);

    ObserverCallbackMethod fileOpenCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleFileOpenRequest);
    messageCenter.AddObserver(NC_FILE_OPEN_REQUEST, observerInstance, fileOpenCallback);

    ObserverCallbackMethod stateCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorStateChanged);
    messageCenter.AddObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, stateCallback);

    ObserverCallbackMethod modeCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleVideoModeChanged);
    messageCenter.AddObserver(NC_VIDEO_MODE_CHANGED, observerInstance, modeCallback);

    ObserverCallbackMethod viewportCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleVideoViewportChanged);
    messageCenter.AddObserver(NC_VIDEO_VIEWPORT_CHANGED, observerInstance, viewportCallback);

    ObserverCallbackMethod resetCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleSystemReset);
    messageCenter.AddObserver(NC_SYSTEM_RESET, observerInstance, resetCallback);

    // The title's unsaved mark follows the media (D-8)
    ObserverCallbackMethod mediaCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleMediaChangesState);
    for (const char* topic : {NC_MEDIA_DIRTY, NC_MEDIA_CLEAN, NC_MEDIA_EJECTED, NC_MEDIA_INSERTED})
        messageCenter.AddObserver(topic, observerInstance, mediaCallback);
    updateUnsavedMediaMark();
}

void MainWindow::unsubscribeFromPerEmulatorEvents()
{
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    Observer* observerInstance = static_cast<Observer*>(this);

    ObserverCallbackMethod screenRefreshCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleMessageScreenRefresh);
    messageCenter.RemoveObserver(NC_VIDEO_FRAME_REFRESH, observerInstance, screenRefreshCallback);

    ObserverCallbackMethod fileOpenCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleFileOpenRequest);
    messageCenter.RemoveObserver(NC_FILE_OPEN_REQUEST, observerInstance, fileOpenCallback);

    ObserverCallbackMethod stateCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleEmulatorStateChanged);
    messageCenter.RemoveObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, stateCallback);

    ObserverCallbackMethod modeCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleVideoModeChanged);
    messageCenter.RemoveObserver(NC_VIDEO_MODE_CHANGED, observerInstance, modeCallback);

    ObserverCallbackMethod viewportCallback =
        static_cast<ObserverCallbackMethod>(&MainWindow::handleVideoViewportChanged);
    messageCenter.RemoveObserver(NC_VIDEO_VIEWPORT_CHANGED, observerInstance, viewportCallback);

    ObserverCallbackMethod resetCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleSystemReset);
    messageCenter.RemoveObserver(NC_SYSTEM_RESET, observerInstance, resetCallback);

    ObserverCallbackMethod mediaCallback = static_cast<ObserverCallbackMethod>(&MainWindow::handleMediaChangesState);
    for (const char* topic : {NC_MEDIA_DIRTY, NC_MEDIA_CLEAN, NC_MEDIA_EJECTED, NC_MEDIA_INSERTED})
        messageCenter.RemoveObserver(topic, observerInstance, mediaCallback);
    setWindowModified(false);
}

void MainWindow::bindEmulatorAudio(std::shared_ptr<Emulator> emulator)
{
    if (!_soundManager || !emulator)
    {
        qWarning() << "MainWindow::bindEmulatorAudio() - Invalid parameters: soundManager="
                   << (_soundManager ? "valid" : "null")
                   << ", emulator=" << (emulator ? QString::fromStdString(emulator->GetId()) : "null");
        return;
    }

    QMutexLocker locker(&_audioMutex);

    // Start audio device on-demand (first emulator bind) to avoid idle hissing
    if (_audioInitialized && !_audioStarted)
    {
        _soundManager->start();
        _audioStarted = true;
        qDebug() << "MainWindow::bindEmulatorAudio() - Audio device started on-demand";
    }

    // Clear audio callback from currently adopted emulator (if any)
    // This prevents multiple emulators from trying to use the same audio device simultaneously
    if (_emulator && _emulator != emulator)
    {
        qDebug() << "MainWindow::bindEmulatorAudio() - Clearing audio callback from previous emulator"
                 << QString::fromStdString(_emulator->GetId());
        _emulator->ClearAudioCallback();
    }

    // An instance starts muted (SoundManager). The interactive GUI unmutes the instance it binds, once; a headless
    // process (offscreen / minimal platform) leaves it muted: only an automation plane (audio/mixer/master) unmutes it.
    // Binding the same instance again keeps whatever mute state the user set.
    // UNREAL_START_MUTED (agents' and tests' windowed runs): the GUI unmutes nothing either, the sound stays off from
    // the first sample until an automation plane or the user unmutes it
    const QString platform = QGuiApplication::platformName();
    const bool headless = platform == QLatin1String("offscreen") || platform == QLatin1String("minimal");
    static const bool startMuted = !qEnvironmentVariableIsEmpty("UNREAL_START_MUTED") &&
                                   qEnvironmentVariable("UNREAL_START_MUTED") != QLatin1String("0");
    if (!headless && !startMuted && _audioBoundId != emulator->GetId())
        emulator->SetHostAudioMuted(false);
    _audioBoundId = emulator->GetId();

    // Bind the audio callback to the new emulator
    qDebug() << "MainWindow::bindEmulatorAudio() - Binding audio callback to emulator"
             << QString::fromStdString(emulator->GetId());
    emulator->SetAudioCallback(_soundManager, &AppSoundManager::audioCallback, _soundManager->occupancyCell(),
                               _soundManager->deviceDescriptor());
    emulator->SetAudioDeviceSampleRate(_soundManager->deviceSampleRate());
    // The device follows the bound machine's feature lowlatency (a shorter period where the platform takes one)
    if (FeatureManager* features = emulator->GetFeatureManager())
        _soundManager->setLowLatency(features->isEnabled(Features::kLowLatency));

    qDebug() << "MainWindow::bindEmulatorAudio() - Audio device now owned by emulator"
             << QString::fromStdString(emulator->GetId());
    qDebug() << "MainWindow::bindEmulatorAudio() - Only this emulator will have audio/video callbacks active";
}

/// An instance the manager removed (or is removing): released, announced as
/// destroyed, or no longer registered. Binding the UI to it would leave every
/// widget and the next unbind calling into a context that is gone
/// A feature changed on some machine (any thread): the bound machine's lowlatency reaches the audio device on the
/// GUI thread
void MainWindow::handleFeatureChanged(int id, Message* message)
{
    (void)id;
    const auto* payload = message ? dynamic_cast<const FeatureChangedPayload*>(message->obj) : nullptr;
    if (!payload || payload->featureId != Features::kLowLatency)
        return;
    const std::string emulatorId = payload->emulatorId.toString();
    const bool enabled = payload->enabled;
    QMetaObject::invokeMethod(this, [this, emulatorId, enabled]() {
        QMutexLocker locker(&_audioMutex);
        if (_soundManager && emulatorId == _audioBoundId)
            _soundManager->setLowLatency(enabled);
    }, Qt::QueuedConnection);
}

bool MainWindow::isEmulatorGone(const std::shared_ptr<Emulator>& emulator)
{
    if (!emulator || emulator->IsReleased() || emulator->IsRetiring())
        return true;
    {
        std::lock_guard<std::mutex> lock(_destroyedEmulatorIdsMutex);
        if (_destroyedEmulatorIds.count(emulator->GetId()))
            return true;
    }
    return _emulatorManager && !_emulatorManager->GetEmulator(emulator->GetId());
}

void MainWindow::setAdoptedEmulatorId(const std::string& id)
{
    std::lock_guard<std::mutex> lock(_destroyedEmulatorIdsMutex);
    _adoptedEmulatorId = id;
}

void MainWindow::adoptEmulator(std::shared_ptr<Emulator> emulator, EmulatorOrigin origin)
{
    if (!emulator)
    {
        qWarning() << "MainWindow::adoptEmulator() - Called with null emulator";
        return;
    }

    // Automation can remove the instance while this runs (a WebAPI DELETE on
    // its own thread). The lease keeps the context alive until we return: the
    // removal waits for it before it frees anything. It is refused once the
    // removal has begun.
    const Emulator::ContextLease lease = emulator->LeaseContext();

    // An adoption queued (selection change, creation) before the instance was
    // removed can run after the removal: refuse it rather than bind a released
    // instance
    if (!lease || isEmulatorGone(emulator))
    {
        qDebug() << "MainWindow::adoptEmulator() - Emulator" << QString::fromStdString(emulator->GetId())
                 << "was removed before the adoption ran; skipping";
        return;
    }

    // If already adopted same emulator, just refresh state
    if (_emulator == emulator)
    {
        qDebug() << "MainWindow::adoptEmulator() - Already adopted this emulator"
                 << QString::fromStdString(emulator->GetId());
        return;
    }

    qDebug() << "MainWindow::adoptEmulator() - Adopting emulator" << QString::fromStdString(emulator->GetId());

    // Unbind from previous emulator if any (does NOT destroy it - keeps running headless)
    if (_emulator)
    {
        unbindFromEmulator();
    }

    // Store reference
    _emulator = emulator;
    _emulatorOrigin = origin;

    // 0. The user's saved sound character (voicing, punch, room) - only on
    // instances this window created, before audio is bound (so before the
    // first audible frame). Adopted instances keep their creator's values
    if (origin == EmulatorOrigin::CreatedByGui)
    {
        EmulatorContext* soundContext = _emulator->GetContext();
        if (soundContext && soundContext->pSoundManager)
            SoundCharacterPreferences::ApplySaved(*soundContext->pSoundManager);
        // The symbol bundles the user switched off stay off (handleSystemReset repeats it for a ROM chosen later)
        if (_emulator->GetDebugManager())
            SymbolBundlePreferences::ApplySaved(_emulator->GetDebugManager()->GetLabelManager());
    }

    // === BINDING SEQUENCE (single canonical order) ===
    // 1. Audio binding
    bindEmulatorAudio(_emulator);

    // 2. Per-emulator event subscriptions
    unsubscribeFromPerEmulatorEvents();
    subscribeToPerEmulatorEvents();

    // 3. Device screen initialization
    auto* context = _emulator->GetContext();
    if (context && context->pScreen)
    {
        try
        {
            auto& framebufferDesc = context->pScreen->GetFramebufferDescriptor();
            _screenWrapper->init(framebufferDesc, *context->pScreen);

            // Match the widget's crop to the emulator being adopted. Viewport crops are
            // absolute pixel insets, so one left over from the previous machine's overscan
            // mode (framebuffer 384x304) keeps cropping a framebuffer that is now 352x288,
            // scaling the wrong source region into the fixed-size widget
            if (_emulator->IsOverscanMode())
                _screenWrapper->setDisplayViewport(_emulator->GetDisplayViewport());
            else
                _screenWrapper->clearDisplayViewport();

            // Paint from the frame-end latched snapshot instead of the live
            // framebuffer - prevents mid-frame tearing (emulation thread
            // overwrites the live buffer while the GUI thread paints it).
            // _screenWrapper->detach() clears this on emulator switch/shutdown.
            Screen* screen = context->pScreen;
            _screenWrapper->setFrameSource(frameSourceFor(screen, context));

            // A ZX-Poly master (started here or through automation) shows its
            // group's double-resolution display frame instead
            attachScreenToZXPolyDisplay();
        }
        catch (const std::exception& e)
        {
            qWarning() << "MainWindow::adoptEmulator() - Failed to initialize device screen:" << e.what();
        }
    }
    _screenWrapper->setEmulator(_emulator);

    // 4. Central binding (triggers DebuggerWindow signals via onBindingBound)
    // This is the SOLE source of truth for DebuggerWindow state
    if (m_binding)
    {
        m_binding->bind(_emulator);
    }

    // Note: No setEmulator() call - binding signals handle DebuggerWindow state

    // 6. Menu manager
    if (_menuManager)
    {
        _menuManager->setActiveEmulator(_emulator);
    }

    // 7. UI state
    updateMenuStates();

    // Debug instrumentation follows the debugger window: on only while it is visible. The adopted instance's own
    // debug mode (an automation client switched it on) is not the window's to switch off
    _debugInstrumentationByUi = false;
    applyDebugInstrumentation(debuggerWindow && debuggerWindow->isVisible());

    // Turbo render cap for this emulator: the display refresh rate we are on
    if (MainLoop* mainLoop = _emulator->GetMainLoop())
        mainLoop->SetTurboRenderMaxFps(_displayRefresh.renderCapHz());

    // 8. Update audio settings widget if open
    if (_audioSettingsWidget)
    {
        _audioSettingsWidget->setEmulator(_emulator);
    }

    // 9. HUD Overlay binding
    if (_hudWrapper)
    {
        _hudModel = std::make_shared<HudModel>(_emulator->GetContext());
        // Set up notification category filtering
        _hudModel->setCategoryFilter([](const char* categoryId) {
            return HudSettingsDialog::isCategoryEnabled(QString::fromUtf8(categoryId));
        });

        _hudModel->setAlwaysShownPrefix("remote");  // the automation session's indicator and toasts
        _hudModel->setTheme(_hudTheme);             // the theme chosen (View/HudTheme, hud_theme)
        _hudWrapper->setModel(_hudModel);
        updateRemoteControlUi();

        // Restore HUD visibility from session state (not from emulator defaults)
        if (_emulator->GetContext() && _emulator->GetContext()->pFeatureManager)
        {
            _emulator->GetContext()->pFeatureManager->setFeature(Features::kHud, _hudOverlayVisible);
        }
        if (_menuManager)
        {
            _menuManager->setHudOverlayChecked(_hudOverlayVisible);
        }
        _hudWrapper->setVisible(_hudOverlayVisible);
        _hudWrapper->syncGeometryWithParent();
    }

#ifdef __linux__
    // Steam Deck Game Mode: the picture as soon as it is made (platform/linux/steamdeckgamemode.h)
    steamdeck::ApplyGameModeFeatures(_emulator->GetFeatureManager());
#endif

    // The published copy follows the new binding
    schedulePublishWindowDisplay();

    if (_ttdWidget)
    {
        _ttdWidget->updateState(_emulator);
    }

    // Commit the adoption against a removal that began while we were binding.
    // Either the destroy notice (MessageCenter worker) already recorded the id -
    // it did not see us as its owner, so back out here, while the lease still
    // keeps the context alive - or it runs after this point and finds
    // _adoptedEmulatorId, cuts the paint path and queues the unbind
    bool removedMeanwhile = false;
    {
        std::lock_guard<std::mutex> lock(_destroyedEmulatorIdsMutex);
        removedMeanwhile = _destroyedEmulatorIds.count(_emulator->GetId()) > 0;
        if (!removedMeanwhile)
            _adoptedEmulatorId = _emulator->GetId();
    }
    if (removedMeanwhile)
    {
        qDebug() << "MainWindow::adoptEmulator() - Emulator" << QString::fromStdString(_emulator->GetId())
                 << "was removed while being adopted; backing out";
        unbindFromEmulator();
        updateMenuStates();
        // Queued: the removed instance may still be listed until its removal ends
        QMetaObject::invokeMethod(this, "tryAdoptRemainingEmulator", Qt::QueuedConnection);
        return;
    }

    qDebug() << "MainWindow::adoptEmulator() - Successfully adopted emulator"
             << QString::fromStdString(_emulator->GetId());

    // The black box starts on an instance this window created (startup, model switch, a slot change's restart)
    applyBlackBox();
}

void MainWindow::handleBlackBoxSettingChanged()
{
    applyBlackBox();
}

void MainWindow::applyBlackBox()
{
    EmulatorContext* context = _emulator ? _emulator->GetContext() : nullptr;
    ttd::TimeTravelController* controller = context ? context->pTimeTravelController : nullptr;
    if (!controller)
        return;

    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
    const bool on = settings.value(QStringLiteral("TimeTravel/BlackBox"), false).toBool();
    const int minutes = std::clamp(settings.value(QStringLiteral("TimeTravel/BlackBoxMinutes"), 5).toInt(), 1, 24 * 60);

    ttd::TTDControl control(context);
    if (on && _emulatorOrigin == EmulatorOrigin::CreatedByGui)
    {
        if (!controller->IsRecording() && !controller->HasHistory())
            (void)control.Execute({"start", {{"black_box", "true"}, {"minutes", std::to_string(minutes)}}});
        else if (controller->IsBlackBox())
            controller->SetBlackBoxMinutes(static_cast<uint32_t>(minutes));
    }
    else if (!on && controller->IsBlackBox())
    {
        if (controller->IsRecording())
            (void)control.Execute({"stop", {}});
        controller->SetBlackBox(false);
    }
}

void MainWindow::unbindFromEmulator()
{
    if (!_emulator)
    {
        return;
    }

    qDebug() << "MainWindow::unbindFromEmulator() - Unbinding from emulator"
             << QString::fromStdString(_emulator->GetId());

    // === UNBINDING SEQUENCE ===
    // CRITICAL: Unbind FIRST so widgets don't access stale emulator via getEmulator()

    // 1. Central binding (must be first - prevents widgets from accessing emulator)
    if (m_binding)
    {
        m_binding->unbind();
    }

    // 2. Menu manager
    if (_menuManager)
    {
        _menuManager->setActiveEmulator(nullptr);
    }

    // 3. Debugger window (now safe - binding already unbound)
    if (debuggerWindow)
    {
        debuggerWindow->setEmulator(nullptr);
    }
    releasePanelHolders();

    // 4. Device screen & HUD overlay
    if (_hudWrapper)
    {
        _hudWrapper->setModel(nullptr);
    }
    _hudModel.reset();
    _screenWrapper->detach();

    // 5. Audio settings widget
    if (_audioSettingsWidget)
    {
        _audioSettingsWidget->setEmulator(nullptr);
    }

#ifdef ENABLE_RECORDING
    // 5b. Video recording widget — clear the active context so it doesn't
    // dereference a dangling pointer after the emulator is destroyed.
    // Recording itself is NOT stopped here: it continues on the original
    // emulator instance until explicit stop or that instance is destroyed.
    if (_videoRecordingWidget)
    {
        _videoRecordingWidget->setEmulator(nullptr);
    }
#endif

    // 6. Per-emulator event subscriptions
    unsubscribeFromPerEmulatorEvents();

    // 7. Audio cleanup (a released instance has none left)
    if (!_emulator->IsReleased())
        _emulator->ClearAudioCallback();

    // 8. Clear reference (does NOT destroy emulator)
    _emulator = nullptr;
    setAdoptedEmulatorId({});

    qDebug() << "MainWindow::unbindFromEmulator() - Emulator unbound (still running headless)";
}

void MainWindow::releaseEmulator()
{
    if (!_emulator)
    {
        return;
    }

    std::string emulatorId = _emulator->GetId();
    qDebug() << "MainWindow::releaseEmulator() - Releasing emulator" << QString::fromStdString(emulatorId);

    // Unbind from the emulator first
    unbindFromEmulator();

    // Remove from manager (destroys emulator)
    _emulatorManager->RemoveEmulator(emulatorId);

    // UI state
    if (!_switchingModel)
    {
        // Only update menu if not in model switch (adoptEmulator handles menu during switch)
        updateMenuStates();
    }

    qDebug() << "MainWindow::releaseEmulator() - Emulator released and destroyed";
}

void MainWindow::refreshViewport()
{
    if (_screenWrapper)
    {
        _screenWrapper->refresh();
    }
}

void MainWindow::adjustWindowHeightForTtdWidget()
{
    if (!_ttdWidget || isMaximized() || isFullScreen())
        return;

    // Re-entrancy guard: resizing the window triggers layout passes which could
    // re-invoke this method via signal cascades. Prevent that.
    if (_adjustingTtdHeight)
        return;
    _adjustingTtdHeight = true;

    const int targetTtdHeight = _ttdWidget->desiredHeight();
    const int delta = targetTtdHeight - _lastTtdWidgetHeight;

    if (delta != 0)
    {
        _lastTtdWidgetHeight = targetTtdHeight;

        const int newWindowHeight = height() + delta;
        resize(width(), std::max(minimumHeight(), newWindowHeight));

        if (ui->verticalLayout)
        {
            ui->verticalLayout->activate();
        }

        if (_screenWrapper)
        {
            _screenWrapper->fitToParent();
        }
        if (ui->contentFrame)
        {
            ui->contentFrame->update();
        }
    }

    _adjustingTtdHeight = false;
}

#ifdef ENABLE_RECORDING
void MainWindow::adjustWindowHeightForRecordingWidget()
{
    if (!_recordingWidget || isMaximized() || isFullScreen())
        return;

    if (_adjustingRecordingHeight)
        return;
    _adjustingRecordingHeight = true;

    const int targetRecordingHeight = _recordingWidget->desiredHeight();
    const int delta = targetRecordingHeight - _lastRecordingWidgetHeight;

    if (delta != 0)
    {
        _lastRecordingWidgetHeight = targetRecordingHeight;

        const int newWindowHeight = height() + delta;
        resize(width(), std::max(minimumHeight(), newWindowHeight));

        if (ui->verticalLayout)
        {
            ui->verticalLayout->activate();
        }

        if (_screenWrapper)
        {
            _screenWrapper->fitToParent();
        }
        if (ui->contentFrame)
        {
            ui->contentFrame->update();
        }
    }

    _adjustingRecordingHeight = false;
}
#endif

// region <Mutually Exclusive Top Panels>

/**
 * @brief Register a top banner widget in the mutually exclusive panel collection.
 *
 * Unreal-NG supports multiple expandable top-docked control banners (e.g. Time Travel
 * Debugging timeline, Video/Audio Recording control bar, and future diagnostic/profiling tools).
 * To maintain a clean, uncluttered layout and prevent excessive vertical growth of the emulator
 * window, these panels are mutually exclusive when active.
 *
 * @param widget Pointer to the QWidget instance.
 * @param isVisibleByUser Functor returning whether the widget is currently intended to be visible by the user.
 * @param setVisibleByUser Functor setting the user visibility state of the widget (showing/hiding and adjusting layout).
 */
void MainWindow::registerExclusiveTopPanel(QWidget* widget,
                                           std::function<bool()> isVisibleByUser,
                                           std::function<void(bool)> setVisibleByUser)
{
    if (!widget)
        return;

    _exclusiveTopPanels.push_back({widget, std::move(isVisibleByUser), std::move(setVisibleByUser)});
}

/**
 * @brief Closes all registered top panels except the specified one.
 *
 * Protected with a re-entrancy guard (_closingOtherPanels) so cascading visibility signals
 * during panel closing cannot cause recursive closure or loop cycles.
 *
 * @param exceptWidget Pointer to the panel that should remain open (all others are closed).
 */
void MainWindow::closeOtherExclusiveTopPanels(QWidget* exceptWidget)
{
    if (_closingOtherPanels)
        return;

    _closingOtherPanels = true;
    for (const auto& entry : _exclusiveTopPanels)
    {
        if (entry.widget != exceptWidget && entry.widget)
        {
            if (entry.isVisibleByUser && entry.isVisibleByUser())
            {
                if (entry.setVisibleByUser)
                {
                    entry.setVisibleByUser(false);
                }
            }
        }
    }
    _closingOtherPanels = false;
}

// endregion </Mutually Exclusive Top Panels>

void MainWindow::handleTtdToggled(bool visible)
{
    if (!_ttdWidget)
        return;

    if (_ttdWidget->isVisibleByUser() == visible)
        return;

    _ttdWidget->setVisibleByUser(visible);
}

void MainWindow::onBindingStateChanged(EmulatorStateEnum state)
{
    qDebug() << "MainWindow::onBindingStateChanged(" << getEmulatorStateName(state) << ")";

    // Menus, toolbar and status bar all derive their state from the emulator
    updateMenuStates();

    if (_ttdWidget)
    {
        _ttdWidget->updateState(_emulator);
    }

#ifdef ENABLE_RECORDING
    if (_recordingWidget)
    {
        _recordingWidget->updateState(_emulator);
    }

    // Single mechanism: rebind recording widget on any state change
    if (_videoRecordingWidget)
    {
        std::shared_ptr<Emulator> emulator;
        if (state != StateStopped && state != StateUnknown && m_binding)
            emulator = m_binding->emulatorShared();
        _videoRecordingWidget->setEmulator(std::move(emulator));
    }
#endif
}

void MainWindow::tryAdoptRemainingEmulator()
{
    // Only adopt if we don't currently have an emulator
    // This prevents switching away from the currently adopted emulator when new ones are created
    if (_emulator)
    {
        qDebug() << "MainWindow: Already have adopted emulator" << QString::fromStdString(_emulator->GetId())
                 << "- not adopting another";
        return;
    }

    // Check if there are running emulators we should adopt
    auto* emulatorManager = EmulatorManager::GetInstance();
    if (!emulatorManager)
    {
        return;
    }

    auto emulatorIds = emulatorManager->GetEmulatorIds();

    // Find the most recently created running emulator
    std::shared_ptr<Emulator> latestRunningEmulator = nullptr;
    std::chrono::system_clock::time_point latestCreationTime;

    for (const auto& candidateId : emulatorIds)
    {
        auto candidateEmulator = emulatorManager->GetEmulator(candidateId);
        // A retiring instance is still listed until its removal ends
        if (candidateEmulator && candidateEmulator->IsRunning() && !candidateEmulator->IsRetiring())
        {
            auto creationTime = candidateEmulator->GetCreationTime();
            if (!latestRunningEmulator || creationTime > latestCreationTime)
            {
                latestRunningEmulator = candidateEmulator;
                latestCreationTime = creationTime;
            }
        }
    }

    if (latestRunningEmulator)
    {
        // Adopt the most recently created running emulator
        qDebug() << "MainWindow: Adopting latest running emulator"
                 << QString::fromStdString(latestRunningEmulator->GetId());

        // Use central adoption flow
        adoptEmulator(latestRunningEmulator, EmulatorOrigin::Adopted);

        qDebug() << "MainWindow: Successfully adopted latest running emulator"
                 << QString::fromStdString(latestRunningEmulator->GetId());
    }
    else
    {
        qDebug() << "MainWindow: No running emulators available to adopt";
    }
}

void MainWindow::initializePlatformMacOS()
{
    // Set window flags for macOS
    Qt::WindowFlags flags = windowFlags();
    flags |= Qt::WindowMinimizeButtonHint;
    flags |= Qt::WindowMaximizeButtonHint;
    flags |= Qt::WindowCloseButtonHint;
    flags |= Qt::WindowSystemMenuHint;
    flags |= Qt::WindowTitleHint;
    flags |= Qt::WindowCloseButtonHint;
    flags |= Qt::CustomizeWindowHint;

    // Explicitly disable the fullscreen button
    flags &= ~Qt::WindowFullscreenButtonHint;

    setWindowFlags(flags);

    // Store the original palette for later restoration
    _originalPalette = palette();

    // Store normal geometry
    _normalGeometry = normalGeometry();

    qDebug() << "macOS window initialized with flags:" << flags;
}

void MainWindow::initializePlatformWindows()
{
    // Windows-specific initialization
    // Set window flags for Windows behavior
    this->setWindowFlag(Qt::WindowMaximizeButtonHint);
}

void MainWindow::initializePlatformLinux()
{
    // Linux-specific initialization
    // Set window flags for Linux behavior
    this->setWindowFlag(Qt::WindowMaximizeButtonHint);
}

// endregion </Helper methods>

#include "moc_mainwindow.cpp"
