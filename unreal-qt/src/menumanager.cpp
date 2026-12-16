#include "menumanager.h"

#include <QActionGroup>
#include <QApplication>
#include <QFont>
#include <QMessageBox>
#include <QSettings>
#include <algorithm>
#include <set>
#include <utility>

#include "debugger/externaldebuggers.h"
#include "debugger/metadatasettings.h"
#include "debugger/twintimelineview.h"
#include "debugger/vdac2/ft812debugwindow.h"
#include "widgets/crtprofiles.h"
#include "widgets/slangpresetrunner.h"

#include "base/featuremanager.h"
#include "emulator/buildinfo.h"
#include "emulator/emulator.h"
#include "emulator/keyboardmanager.h"
#include "emulator/savesnapshotchoices.h"
#include "emulator/emulatormanager.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/platform.h"
#include "emulator/zxpoly/zxpolygroup.h"
#include "emulator/machinecatalog.h"
#include "emulator/machinevariants.h"
#include "emulator/capture/recordingcontrol.h"
#include "emulator/media/recentfiles.h"
#include "emulator/notifications.h"
#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#endif
// Avoid Qt 'signals' and 'slots' macro conflicts with core struct members
#undef signals
#undef slots
#include "debugger/ttd/timetravelcontroller.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/io/fdc/fdd.h"
#define signals Q_SIGNALS
#define slots Q_SLOTS
#include "mainwindow.h"

MenuManager::MenuManager(MainWindow* mainWindow, QMenuBar* menuBar, QObject* parent)
    : QObject(parent), _mainWindow(mainWindow), _menuBar(menuBar)
{
    createFileMenu();
    createEditMenu();
    createViewMenu();
    createRunMenu();
    createMachineMenu();
    createDebugMenu();
    createToolsMenu();
    createHelpMenu();

    applyPlatformSpecificSettings();

    // Set initial states (no emulator at startup)
    updateMenuStates(nullptr);

    // Subscribe to emulator state changes
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    Observer* observerInstance = static_cast<Observer*>(this);
    ObserverCallbackMethod stateCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleEmulatorStateChanged);
    messageCenter.AddObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, stateCallback);

    // Subscribe to emulator instance creation events
    ObserverCallbackMethod createCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleEmulatorInstanceCreated);
    messageCenter.AddObserver(NC_EMULATOR_INSTANCE_CREATED, observerInstance, createCallback);

    // Subscribe to FDD disk insert/eject events
    ObserverCallbackMethod diskCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleFDDDiskChanged);
    messageCenter.AddObserver(NC_FDD_DISK_INSERTED, observerInstance, diskCallback);
    messageCenter.AddObserver(NC_FDD_DISK_EJECTED, observerInstance, diskCallback);
    messageCenter.AddObserver(NC_FDD_DISK_PENDING_WRITE, observerInstance, diskCallback);
    messageCenter.AddObserver(NC_FDD_DISK_WRITTEN, observerInstance, diskCallback);

    // TTD recording start/stop arrives as a 'timetravel' feature change; the
    // speed/turbo lock and the speed selection must follow it
    ObserverCallbackMethod speedFeatureCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleSpeedOrFeatureChanged);
    messageCenter.AddObserver(NC_FEATURE_CHANGED, observerInstance, speedFeatureCallback);
    messageCenter.AddObserver(NC_SPEED_CHANGED, observerInstance, speedFeatureCallback);

#ifdef ENABLE_RECORDING
    // Subscribe to recording state changes
    ObserverCallbackMethod recordingCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleRecordingStateChanged);
    messageCenter.AddObserver(NC_RECORDING_STATE, observerInstance, recordingCallback);
#endif
}

MenuManager::~MenuManager()
{
    // Unsubscribe from emulator state changes
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    Observer* observerInstance = static_cast<Observer*>(this);
    ObserverCallbackMethod stateCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleEmulatorStateChanged);
    messageCenter.RemoveObserver(NC_EMULATOR_STATE_CHANGE, observerInstance, stateCallback);

    ObserverCallbackMethod createCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleEmulatorInstanceCreated);
    messageCenter.RemoveObserver(NC_EMULATOR_INSTANCE_CREATED, observerInstance, createCallback);

    // Unsubscribe from FDD disk events
    ObserverCallbackMethod diskCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleFDDDiskChanged);
    messageCenter.RemoveObserver(NC_FDD_DISK_INSERTED, observerInstance, diskCallback);
    messageCenter.RemoveObserver(NC_FDD_DISK_EJECTED, observerInstance, diskCallback);
    messageCenter.RemoveObserver(NC_FDD_DISK_PENDING_WRITE, observerInstance, diskCallback);
    messageCenter.RemoveObserver(NC_FDD_DISK_WRITTEN, observerInstance, diskCallback);

    ObserverCallbackMethod speedFeatureCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleSpeedOrFeatureChanged);
    messageCenter.RemoveObserver(NC_FEATURE_CHANGED, observerInstance, speedFeatureCallback);
    messageCenter.RemoveObserver(NC_SPEED_CHANGED, observerInstance, speedFeatureCallback);

#ifdef ENABLE_RECORDING
    // Unsubscribe from recording state changes
    ObserverCallbackMethod recordingCallback =
        static_cast<ObserverCallbackMethod>(&MenuManager::handleRecordingStateChanged);
    messageCenter.RemoveObserver(NC_RECORDING_STATE, observerInstance, recordingCallback);
#endif
}

void MenuManager::createFileMenu()
{
    _fileMenu = _menuBar->addMenu(tr("&File"));

    // Open (generic)
    _openAction = _fileMenu->addAction(tr("&Open..."));
    _openAction->setShortcut(QKeySequence::Open);
    _openAction->setStatusTip(tr("Open a file (snapshot, tape, or disk)"));
    connect(_openAction, &QAction::triggered, this, &MenuManager::openFileRequested);

    _fileMenu->addSeparator();

    // Open Snapshot
    _openSnapshotAction = _fileMenu->addAction(tr("Open &Snapshot..."));
    _openSnapshotAction->setStatusTip(tr("Load a snapshot file (.z80, .sna, .szx) a TS-Conf program (.spg) or a ZX Spectrum Next program (.nex)"));
    connect(_openSnapshotAction, &QAction::triggered, this, &MenuManager::openSnapshotRequested);

    // Open Tape
    _openTapeAction = _fileMenu->addAction(tr("Open &Tape..."));
    _openTapeAction->setStatusTip(tr("Load a tape file (.tap, .tzx)"));
    connect(_openTapeAction, &QAction::triggered, this, &MenuManager::openTapeRequested);

    // Open Disk
    _openDiskAction = _fileMenu->addAction(tr("Open &Disk..."));
    _openDiskAction->setStatusTip(tr("Load a disk image (.trd, .scl, .fdi)"));
    connect(_openDiskAction, &QAction::triggered, this, &MenuManager::openDiskRequested);

    // Insert Medium: a file, then the slot chooser with every slot that takes it
    _insertMediumAction = _fileMenu->addAction(tr("&Insert Medium..."));
    _insertMediumAction->setStatusTip(tr("Put a disk, tape, CD, hard-disk or card image into a slot you choose"));
    connect(_insertMediumAction, &QAction::triggered, this, &MenuManager::insertMediumRequested);

    // Open ZX-Poly: a four-CPU ZX-Poly machine from a .zxp snapshot or a multiloader disk
    _openZXPolyAction = _fileMenu->addAction(tr("Open &ZX-Poly..."));
    _openZXPolyAction->setStatusTip(tr("Run a ZX-Poly edition (.zxp snapshot or .trd/.scl multiloader disk) on four synchronized machines"));
    connect(_openZXPolyAction, &QAction::triggered, this, &MenuManager::openZXPolyRequested);

    // Import audio → tape image (tape-audio-bridge §7.3): recognize a
    // WAV/FLAC/MP3 recording back into a .tzx/.tap image
    _importAudioTapeAction = _fileMenu->addAction(tr("Import &Audio to Tape..."));
    _importAudioTapeAction->setStatusTip(tr("Recognize a WAV/FLAC/MP3 recording into a .tzx/.tap tape image"));
    connect(_importAudioTapeAction, &QAction::triggered, this, &MenuManager::importAudioTapeRequested);

    // RZX recordings open with Open / Open Snapshot; this ends a playback early
    _stopRzxAction = _fileMenu->addAction(tr("Stop &RZX Playback"));
    _stopRzxAction->setStatusTip(tr("Stop playing the RZX recording; the machine continues live"));
    _stopRzxAction->setEnabled(false);
    connect(_stopRzxAction, &QAction::triggered, this, &MenuManager::stopRzxRequested);

    _fileMenu->addSeparator();

    // Save Snapshot submenu: the items follow what the running machine can be saved in (updateSaveSnapshotMenu)
    _saveSnapshotMenu = _fileMenu->addMenu(tr("&Save Snapshot"));
    _saveSnapshotMenu->setToolTipsVisible(true);

    _saveSnapshotAction = _saveSnapshotMenu->addAction(tr("Save Snapshot..."));
    _saveSnapshotAction->setShortcut(QKeySequence::Save);
    connect(_saveSnapshotAction, &QAction::triggered, this, [this]() { emit saveSnapshotRequested(QString()); });
    _saveSnapshotMenu->addSeparator();

    _saveSnapshotSZXAction = _saveSnapshotMenu->addAction(tr("Save as .szx..."));
    connect(_saveSnapshotSZXAction, &QAction::triggered, this, [this]() { emit saveSnapshotRequested("szx"); });
    _saveSnapshotZ80Action = _saveSnapshotMenu->addAction(tr("Save as .z80..."));
    connect(_saveSnapshotZ80Action, &QAction::triggered, this, [this]() { emit saveSnapshotRequested("z80"); });
    _saveSnapshotSNAAction = _saveSnapshotMenu->addAction(tr("Save as .sna..."));
    connect(_saveSnapshotSNAAction, &QAction::triggered, this, [this]() { emit saveSnapshotRequested("sna"); });
    // The answer depends on the machine's mode (a Sprinter at the DSS prompt, a TS-Conf in its native mode): ask at the moment the menu opens
    connect(_saveSnapshotMenu, &QMenu::aboutToShow, this, [this]() { updateSaveSnapshotMenu(_activeEmulator.lock()); });

    // Save Disk submenu
    _saveDiskMenu = _fileMenu->addMenu(tr("Save &Disk"));
    
    // Save Disk (to original path)
    _saveDiskAction = _saveDiskMenu->addAction(tr("Save Disk"));
    _saveDiskAction->setStatusTip(tr("Save disk image to its original file (TRD / SCL / UDI); non TR-DOS content is re-targeted to UDI"));
    connect(_saveDiskAction, &QAction::triggered, this, &MenuManager::saveDiskRequested);
    
    // Save as TRD
    _saveDiskTRDAction = _saveDiskMenu->addAction(tr("Save as .trd..."));
    _saveDiskTRDAction->setStatusTip(tr("Save disk image in TRD format"));
    connect(_saveDiskTRDAction, &QAction::triggered, this, &MenuManager::saveDiskAsTRDRequested);
    
    // Save as SCL
    _saveDiskSCLAction = _saveDiskMenu->addAction(tr("Save as .scl..."));
    _saveDiskSCLAction->setStatusTip(tr("Save disk image in SCL format"));
    connect(_saveDiskSCLAction, &QAction::triggered, this, &MenuManager::saveDiskAsSCLRequested);

    // Save as UDI (lossless raw track image)
    _saveDiskUDIAction = _saveDiskMenu->addAction(tr("Save as .udi..."));
    _saveDiskUDIAction->setStatusTip(tr("Save disk image in UDI format (lossless: keeps any track layout)"));
    connect(_saveDiskUDIAction, &QAction::triggered, this, &MenuManager::saveDiskAsUDIRequested);

    _fileMenu->addSeparator();

    // Recent Files: the core's list (RecentFiles, the same every automation plane and the deck's media.open_recent
    // show), built each time the submenu opens
    _recentFilesMenu = _fileMenu->addMenu(tr("Recent &Files"));
    _recentFilesMenu->setStatusTip(tr("Open one of the files opened lately"));
    connect(_recentFilesMenu, &QMenu::aboutToShow, this, [this]() {
        _recentFilesMenu->clear();
        const std::vector<RecentFiles::Entry> files = RecentFiles::Instance().List();
        if (files.empty())
        {
            _recentFilesMenu->addAction(tr("(none yet)"))->setEnabled(false);
            return;
        }
        std::string kind;
        for (const RecentFiles::Entry& entry : files)
        {
            if (!kind.empty() && entry.kind != kind)
                _recentFilesMenu->addSeparator();
            kind = entry.kind;
            const QString path = QString::fromStdString(entry.path);
            QAction* action = _recentFilesMenu->addAction(
                QString("%1  (%2)").arg(QString::fromStdString(entry.name), QString::fromStdString(entry.kind)));
            action->setStatusTip(path);
            action->setToolTip(path);
            connect(action, &QAction::triggered, this, [this, path]() { emit openRecentFileRequested(path); });
        }
        _recentFilesMenu->addSeparator();
        connect(_recentFilesMenu->addAction(tr("Clear Recent Files")), &QAction::triggered, this,
                []() { RecentFiles::Instance().Clear(); });
    });

    _fileMenu->addSeparator();

    // Exit
    _exitAction = _fileMenu->addAction(tr("E&xit"));
    _exitAction->setShortcut(QKeySequence::Quit);
    _exitAction->setStatusTip(tr("Exit the application"));
    connect(_exitAction, &QAction::triggered, _mainWindow, &QMainWindow::close);
}

void MenuManager::createEditMenu()
{
    _editMenu = _menuBar->addMenu(tr("&Edit"));

    // Preferences
    _preferencesAction = _editMenu->addAction(tr("&Preferences..."));
    _preferencesAction->setShortcut(QKeySequence::Preferences);
    _preferencesAction->setStatusTip(tr("Configure emulator settings"));
    _preferencesAction->setEnabled(false);  // TODO: Implement preferences dialog
}

void MenuManager::createViewMenu()
{
    _viewMenu = _menuBar->addMenu(tr("&View"));

    // Log Window
    _logWindowAction = _viewMenu->addAction(tr("&Log Window"));
    _logWindowAction->setStatusTip(tr("Show/hide log window"));
    _logWindowAction->setCheckable(true);
    _logWindowAction->setChecked(true);
    connect(_logWindowAction, &QAction::triggered, this, &MenuManager::logWindowToggled);

    // ZX Next: the layers of the last frame one by one, with a pixel inspector (design-layer-capture.md L4)
    _nextLayersAction = _viewMenu->addAction(tr("&Next Layers"));
    _nextLayersAction->setStatusTip(tr("ZX Spectrum Next: show/hide the per-layer view and the pixel inspector"));
    _nextLayersAction->setCheckable(true);
    _nextLayersAction->setChecked(false);
    connect(_nextLayersAction, &QAction::triggered, this, &MenuManager::nextLayersToggled);

    // The machine's own keyboard to click (POC 031 pictures, unrealqt.osd_keyboard)
    _osdKeyboardAction = _viewMenu->addAction(tr("On-screen &Keyboard"));
    _osdKeyboardAction->setStatusTip(tr("Show/hide the emulated machine's keyboard to click"));
    _osdKeyboardAction->setCheckable(true);
    _osdKeyboardAction->setChecked(false);
    connect(_osdKeyboardAction, &QAction::triggered, this, &MenuManager::osdKeyboardToggled);

    _viewMenu->addSeparator();

    // Toolbar (transport toolbar under the menu bar)
    _toolBarAction = _viewMenu->addAction(tr("&Toolbar"));
    _toolBarAction->setStatusTip(tr("Show/hide toolbar"));
    _toolBarAction->setCheckable(true);
    _toolBarAction->setChecked(true);
    connect(_toolBarAction, &QAction::triggered, this, &MenuManager::toolBarToggled);

    // Status bar (device LEDs and FPS at the bottom of the window)
    _statusBarAction = _viewMenu->addAction(tr("&Status Bar"));
    _statusBarAction->setStatusTip(tr("Show/hide status bar"));
    _statusBarAction->setCheckable(true);
    _statusBarAction->setChecked(true);
    connect(_statusBarAction, &QAction::triggered, this, &MenuManager::statusBarToggled);

    // HUD overlay (on-screen toasts, indicators, picture augmentation)
    _hudOverlayAction = _viewMenu->addAction(tr("&HUD Overlay"));
    _hudOverlayAction->setStatusTip(tr("Show/hide on-screen HUD overlay (toasts, indicators)"));
    _hudOverlayAction->setCheckable(true);
    _hudOverlayAction->setChecked(false);
    connect(_hudOverlayAction, &QAction::triggered, this, &MenuManager::hudOverlayToggled);

    _viewMenu->addSeparator();

    // GPU acceleration toggle
    _gpuAccelerationAction = _viewMenu->addAction(tr("&GPU Acceleration"));
    _gpuAccelerationAction->setStatusTip(tr("Use GPU for display rendering (faster scaling, enables CRT effects)"));
    _gpuAccelerationAction->setCheckable(true);
    _gpuAccelerationAction->setChecked(false);
    connect(_gpuAccelerationAction, &QAction::triggered, this, &MenuManager::gpuAccelerationToggled);

    // Renderer submenu: what the GPU screen draws with (a build with Vulkan only)
    _rendererMenu = _viewMenu->addMenu(tr("Re&nderer"));
    _rendererMenu->setStatusTip(tr("The graphics API the GPU screen draws with"));
    auto* rendererGroup = new QActionGroup(this);
    rendererGroup->setExclusive(true);
    _rendererGlAction = _rendererMenu->addAction(tr("&OpenGL"));
    _rendererVulkanAction = _rendererMenu->addAction(tr("&Vulkan"));
    for (QAction* action : {_rendererGlAction, _rendererVulkanAction})
    {
        action->setCheckable(true);
        rendererGroup->addAction(action);
    }
    _rendererGlAction->setChecked(true);
    _rendererMenu->menuAction()->setVisible(false);
    connect(_rendererGlAction, &QAction::triggered, this, [this]() { emit rendererChanged(QStringLiteral("gl")); });
    connect(_rendererVulkanAction, &QAction::triggered, this,
            [this]() { emit rendererChanged(QStringLiteral("vulkan")); });

    // CRT effects (scanlines, curvature - GPU only)
    _crtEffectsAction = _viewMenu->addAction(tr("C&RT Effects"));
    _crtEffectsAction->setStatusTip(tr("Toggle CRT display effects (scanlines, curvature) - requires GPU acceleration"));
    _crtEffectsAction->setCheckable(true);
    _crtEffectsAction->setChecked(false);
    _crtEffectsAction->setEnabled(false);  // Disabled until GPU is enabled
    connect(_crtEffectsAction, &QAction::triggered, this, &MenuManager::crtEffectsToggled);

    // CRT profile submenu
    _crtProfileMenu = _viewMenu->addMenu(tr("CRT &Profile"));
    _crtProfileMenu->setEnabled(false);
    _crtProfileGroup = new QActionGroup(this);
    populateCrtProfileMenu();

    // Temporal blending (gigascreen flicker smoothing) - works for both GPU and software
    _temporalBlendingAction = _viewMenu->addAction(tr("&Temporal Blending"));
    _temporalBlendingAction->setStatusTip(tr("Smooth gigascreen flicker by blending multiple frames"));
    _temporalBlendingAction->setCheckable(true);
    _temporalBlendingAction->setChecked(false);
    connect(_temporalBlendingAction, &QAction::triggered, this, &MenuManager::temporalBlendingToggled);

    // The machine's frames even on the display: VRR, else a display rate fitting the machine's, else interpolation
    _videoSyncAction = _viewMenu->addAction(tr("Video &Synchronization"));
    _videoSyncAction->setStatusTip(tr("Show every frame for the same time: the display's VRR, else a display rate "
                                      "fitting the machine's (50 / 100 Hz), else interpolation between the frames"));
    _videoSyncAction->setCheckable(true);
    _videoSyncAction->setChecked(false);
    connect(_videoSyncAction, &QAction::triggered, this, &MenuManager::videoSyncToggled);

    // Full Screen
    // Single full-screen entry: Cmd+F on macOS, Alt+Enter elsewhere (KeyboardManager::fullScreenKey).
    // Cocoa's own "Enter Full Screen" View-menu item is suppressed in main().
    _fullScreenAction = _viewMenu->addAction(
        tr("&Full Screen") + "\t" + QKeySequence(KeyboardManager::fullScreenKey()).toString(QKeySequence::NativeText));
    // Shortcut is handled by app-wide QShortcut in MainWindow (works when menu hidden)
    _fullScreenAction->setStatusTip(tr("Toggle full screen mode"));
    _fullScreenAction->setCheckable(true);
    connect(_fullScreenAction, &QAction::triggered, this, &MenuManager::fullScreenToggled);

    _viewMenu->addSeparator();

    // Fixed scale presets: resize the window so the emulator screen (352x288 frame,
    // the same frame in overscan mode) is shown at an integer scale plus the chrome
    _scaleMenu = _viewMenu->addMenu(tr("&Scale"));
    for (int scale = 1; scale <= 4; ++scale)
    {
        QAction* action = _scaleMenu->addAction(tr("%1x (%2x%3)").arg(scale).arg(352 * scale).arg(288 * scale));
        action->setStatusTip(tr("Resize the window to show the screen at %1x").arg(scale));
        connect(action, &QAction::triggered, this, [this, scale]() { emit scaleRequested(scale); });
        _scaleActions.push_back(action);
    }
    _scaleMenu->addSeparator();
    // Any other size (maximized, full screen, resized by hand): a whole multiple with black around it, or fill it
    _integerScaleAction = _scaleMenu->addAction(tr("&Integer Scaling"));
    _integerScaleAction->setStatusTip(
        tr("Show the picture at the largest whole multiple that fits the window, black around it (every pixel alike)"));
    _integerScaleAction->setCheckable(true);
    _integerScaleAction->setChecked(true);
    connect(_integerScaleAction, &QAction::triggered, this, &MenuManager::integerScaleToggled);

    _viewMenu->addSeparator();

    // Overscan mode (Pentagon only - 384x304 with extended border)
    _overscanAction = _viewMenu->addAction(tr("&Overscan Mode"));
    _overscanAction->setStatusTip(tr("Pentagon overscan mode (384x304) - shows invisible border areas"));
    _overscanAction->setCheckable(true);
    _overscanAction->setEnabled(false);  // Enabled only for Pentagon
    connect(_overscanAction, &QAction::triggered, this, &MenuManager::overscanModeToggled);

    // Picture submenu: which part of the frame the window shows, on every machine
    QMenu* pictureMenu = _viewMenu->addMenu(tr("&Picture"));
    pictureMenu->setStatusTip(tr("Which part of the frame the window shows"));
    _pictureViewGroup = new QActionGroup(this);
    _pictureViewGroup->setExclusive(true);
    const char* pictureTitles[3] = {"&Full frame", "&Screen (without border)", "&Content (layers' clip window)"};
    for (int mode = 0; mode < 3; ++mode)
    {
        _pictureViewActions[mode] = pictureMenu->addAction(tr(pictureTitles[mode]));
        _pictureViewActions[mode]->setCheckable(true);
        _pictureViewGroup->addAction(_pictureViewActions[mode]);
        connect(_pictureViewActions[mode], &QAction::triggered, this, [this, mode]() { emit pictureViewChanged(mode); });
    }
    _pictureViewActions[0]->setChecked(true);

    // Viewport submenu (only meaningful in overscan mode)
    _viewportMenu = _viewMenu->addMenu(tr("Display &Viewport"));
    _viewportMenu->setStatusTip(tr("Crop framebuffer for display"));
    _viewportMenu->setEnabled(false);  // Enabled when overscan is active

    _viewportGroup = new QActionGroup(this);
    _viewportGroup->setExclusive(true);

    _viewportFullOverscanAction = _viewportMenu->addAction(tr("&Full Overscan (384x304)"));
    _viewportFullOverscanAction->setCheckable(true);
    _viewportGroup->addAction(_viewportFullOverscanAction);
    connect(_viewportFullOverscanAction, &QAction::triggered, this, [this]() { emit viewportChanged(0); });

    _viewportSymmetricAction = _viewportMenu->addAction(tr("&Symmetric Horizontal (352x304)"));
    _viewportSymmetricAction->setCheckable(true);
    _viewportSymmetricAction->setChecked(true);  // Default viewport
    _viewportGroup->addAction(_viewportSymmetricAction);
    connect(_viewportSymmetricAction, &QAction::triggered, this, [this]() { emit viewportChanged(1); });

    _viewportStandardAction = _viewportMenu->addAction(tr("S&tandard (352x288)"));
    _viewportStandardAction->setCheckable(true);
    _viewportGroup->addAction(_viewportStandardAction);
    connect(_viewportStandardAction, &QAction::triggered, this, [this]() { emit viewportChanged(2); });

    _viewportScreenOnlyAction = _viewportMenu->addAction(tr("Screen &Only (256x192)"));
    _viewportScreenOnlyAction->setCheckable(true);
    _viewportGroup->addAction(_viewportScreenOnlyAction);
    connect(_viewportScreenOnlyAction, &QAction::triggered, this, [this]() { emit viewportChanged(3); });
}

void MenuManager::setDebuggerChecked(bool checked)
{
    if (_debuggerAction)
    {
        _debuggerAction->setChecked(checked);
    }
}

void MenuManager::setToolBarChecked(bool checked)
{
    if (_toolBarAction)
    {
        _toolBarAction->setChecked(checked);
    }
}

void MenuManager::setIntegerScaleChecked(bool checked)
{
    if (_integerScaleAction)
        _integerScaleAction->setChecked(checked);
}

void MenuManager::setStatusBarChecked(bool checked)
{
    if (_statusBarAction)
    {
        _statusBarAction->setChecked(checked);
    }
}

void MenuManager::setHudOverlayChecked(bool checked)
{
    if (_hudOverlayAction)
    {
        _hudOverlayAction->setChecked(checked);
    }
}

void MenuManager::setGpuAccelerationChecked(bool checked)
{
    if (_gpuAccelerationAction)
    {
        _gpuAccelerationAction->setChecked(checked);
    }
}

void MenuManager::setGpuAccelerationAvailable(bool available)
{
    if (_gpuAccelerationAction)
    {
        _gpuAccelerationAction->setEnabled(available);
        if (!available)
        {
            _gpuAccelerationAction->setStatusTip(tr("GPU acceleration not available on this system"));
        }
    }
}

void MenuManager::setRenderer(const QString& wanted, bool vulkanOffered, bool vulkanBuilt)
{
    if (!_rendererMenu)
        return;
    _rendererMenu->menuAction()->setVisible(vulkanBuilt);
    _rendererVulkanAction->setEnabled(vulkanOffered);
    _rendererVulkanAction->setStatusTip(vulkanOffered ? tr("Draw with Vulkan")
                                                      : tr("No hardware Vulkan 1.3 GPU on this system"));
    (wanted == QLatin1String("vulkan") ? _rendererVulkanAction : _rendererGlAction)->setChecked(true);
}

void MenuManager::setCrtEffectsChecked(bool checked)
{
    if (_crtEffectsAction)
    {
        _crtEffectsAction->setChecked(checked);
    }
}

void MenuManager::setCrtEffectsEnabled(bool enabled)
{
    if (_crtEffectsAction)
    {
        _crtEffectsAction->setEnabled(enabled);
        _crtEffectsAction->setStatusTip(tr("Toggle CRT display effects (scanlines, phosphor mask) - GPU or SIMD accelerated"));
    }
    if (_crtProfileMenu)
    {
        _crtProfileMenu->setEnabled(enabled);
    }
}

void MenuManager::setTemporalBlendingChecked(bool checked)
{
    if (_temporalBlendingAction)
    {
        _temporalBlendingAction->setChecked(checked);
    }
}

void MenuManager::setVideoSyncChecked(bool checked)
{
    if (_videoSyncAction && _videoSyncAction->isChecked() != checked)
        _videoSyncAction->setChecked(checked);
}

void MenuManager::setTemporalBlendingEnabled(bool enabled)
{
    if (_temporalBlendingAction)
    {
        _temporalBlendingAction->setEnabled(enabled);
    }
}

void MenuManager::setCrtProfile(int profileIndex)
{
    if (_crtProfileGroup)
    {
        QList<QAction*> actions = _crtProfileGroup->actions();
        if (profileIndex >= 0 && profileIndex < actions.size())
        {
            actions[profileIndex]->setChecked(true);
        }
    }
}

void MenuManager::setCrtShader(const QString& name)
{
    if (!_crtProfileGroup)
        return;
    for (QAction* action : _crtProfileGroup->actions())
    {
        if (action->property("shaderName").toString() == name)
            action->setChecked(true);
    }
}

void MenuManager::setCustomShadersEnabled(bool enabled)
{
    if (!_crtProfileGroup)
        return;
    for (QAction* action : _crtProfileGroup->actions())
    {
        if (action->property("shaderName").isValid())
            action->setEnabled(enabled);
    }
}

void MenuManager::populateCrtProfileMenu()
{
    if (!_crtProfileMenu || !_crtProfileGroup)
        return;

    _crtProfileMenu->clear();

    // Add built-in profiles
    auto profiles = CRTProfileParams::AllProfiles();
    int index = 0;
    for (CRTProfile profile : profiles)
    {
        QString name = CRTProfileParams::ProfileName(profile);
        QString desc = CRTProfileParams::ProfileDescription(profile);

        QAction* action = _crtProfileMenu->addAction(name);
        action->setCheckable(true);
        action->setStatusTip(desc);
        action->setData(index);
        _crtProfileGroup->addAction(action);

        connect(action, &QAction::triggered, this, [this, index]() {
            emit crtProfileChanged(index);
        });

        if (profile == CRTProfile::None)
            action->setChecked(true);

        index++;
    }

    // The libretro presets built in (GPU only), then the custom shaders
    _crtProfileMenu->addSeparator();
    const QStringList presets = SlangPresetRunner::availablePresets();
    for (const QString& presetName : presets)
    {
        QAction* action = _crtProfileMenu->addAction(presetName);
        action->setCheckable(true);
        action->setStatusTip(tr("libretro shader preset %1 (GPU acceleration only)").arg(presetName));
        action->setData(-1);
        action->setProperty("shaderName", presetName);
        _crtProfileGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, presetName]() { emit crtShaderChanged(presetName); });
    }
    _crtProfileMenu->addSeparator();

    // Scan for custom shaders
    CRTShaderManager::instance().scanShaderDirectory();
    auto customShaders = CRTShaderManager::instance().availableShaders();
    customShaders.erase(std::remove_if(customShaders.begin(), customShaders.end(),
                                       [&presets](const QString& name) { return presets.contains(name); }),
                        customShaders.end());

    if (!customShaders.empty())
    {
        for (const QString& shaderName : customShaders)
        {
            QAction* action = _crtProfileMenu->addAction(shaderName + " (custom)");
            action->setCheckable(true);
            action->setStatusTip(tr("Custom shader: %1 (GPU acceleration only)").arg(shaderName));
            action->setData(-1);  // Custom shader marker
            action->setProperty("shaderName", shaderName);
            _crtProfileGroup->addAction(action);

            connect(action, &QAction::triggered, this, [this, shaderName]() { emit crtShaderChanged(shaderName); });
        }
    }
    else
    {
        QAction* placeholder = _crtProfileMenu->addAction(tr("(No custom shaders)"));
        placeholder->setEnabled(false);
    }
}

void MenuManager::setMediaPanelChecked(bool checked)
{
    // Sync from the panel's own close box; setChecked never re-emits triggered
    if (_mediaPanelAction)
        _mediaPanelAction->setChecked(checked);
}

void MenuManager::setNextLayersChecked(bool checked)
{
    if (_nextLayersAction)
        _nextLayersAction->setChecked(checked);
}

void MenuManager::setOsdKeyboardChecked(bool checked)
{
    if (_osdKeyboardAction)
        _osdKeyboardAction->setChecked(checked);
}

void MenuManager::setSlotsWindowChecked(bool checked)
{
    if (_slotsWindowAction)
        _slotsWindowAction->setChecked(checked);
}

void MenuManager::setMidiActivityChecked(bool checked)
{
    if (_midiActivityAction)
        _midiActivityAction->setChecked(checked);
}

void MenuManager::setNetworkWindowChecked(bool checked)
{
    if (_networkWindowAction)
        _networkWindowAction->setChecked(checked);
}

void MenuManager::setTrafficWindowChecked(bool checked)
{
    if (_trafficWindowAction)
        _trafficWindowAction->setChecked(checked);
}

void MenuManager::setFt812DebugChecked(bool checked)
{
    if (_ft812DebugAction)
        _ft812DebugAction->setChecked(checked);
}

void MenuManager::setTapeManagerChecked(bool checked)
{
    // Sync from the TapeManagerWindow's own close box; setChecked never
    // re-emits triggered, so this cannot recurse into the toggle handler
    if (_tapeManagerAction)
    {
        _tapeManagerAction->setChecked(checked);
    }
}

void MenuManager::createRunMenu()
{
    _runMenu = _menuBar->addMenu(tr("&Run"));

    // Start
    _startAction = _runMenu->addAction(tr("&Start"));
    _startAction->setStatusTip(tr("Start emulation"));
    connect(_startAction, &QAction::triggered, this, &MenuManager::startRequested);

    // Pause
    _pauseAction = _runMenu->addAction(tr("&Pause"));
    _pauseAction->setStatusTip(tr("Pause emulation"));
    _pauseAction->setEnabled(false);
    connect(_pauseAction, &QAction::triggered, this, &MenuManager::pauseRequested);

    // Resume
    _resumeAction = _runMenu->addAction(tr("Res&ume"));
    _resumeAction->setStatusTip(tr("Resume emulation"));
    _resumeAction->setEnabled(false);
    connect(_resumeAction, &QAction::triggered, this, &MenuManager::resumeRequested);

    // Stop
    _stopAction = _runMenu->addAction(tr("S&top"));
    _stopAction->setStatusTip(tr("Stop emulation"));
    _stopAction->setEnabled(false);
    connect(_stopAction, &QAction::triggered, this, &MenuManager::stopRequested);

    _runMenu->addSeparator();

    // Reset
    _resetAction = _runMenu->addAction(tr("&Reset"));
    _resetAction->setStatusTip(tr("Reset emulator"));
    connect(_resetAction, &QAction::triggered, this, &MenuManager::resetRequested);

    // Hard reset: a power cycle (the ZX Next runs its boot ROM and firmware again; Reset above is the reset button)
    _hardResetAction = _runMenu->addAction(tr("&Hard Reset (Power Cycle)"));
    _hardResetAction->setStatusTip(tr("Power-cycle the machine: the board's power-on state, firmware boot included"));
    connect(_hardResetAction, &QAction::triggered, this, &MenuManager::hardResetRequested);

    _runMenu->addSeparator();

    // Speed submenu
    _speedMenu = _runMenu->addMenu(tr("&Speed"));
    _speedGroup = new QActionGroup(this);
    _speedGroup->setExclusive(true);

    _speed1xAction = _speedMenu->addAction(tr("1x (Normal)"));
    _speed1xAction->setCheckable(true);
    _speed1xAction->setChecked(true);
    _speedGroup->addAction(_speed1xAction);
    connect(_speed1xAction, &QAction::triggered, this, [this]() { emit speedMultiplierChanged(1); });

    _speed2xAction = _speedMenu->addAction(tr("2x (Fast)"));
    _speed2xAction->setCheckable(true);
    _speedGroup->addAction(_speed2xAction);
    connect(_speed2xAction, &QAction::triggered, this, [this]() { emit speedMultiplierChanged(2); });

    _speed4xAction = _speedMenu->addAction(tr("4x (Very Fast)"));
    _speed4xAction->setCheckable(true);
    _speedGroup->addAction(_speed4xAction);
    connect(_speed4xAction, &QAction::triggered, this, [this]() { emit speedMultiplierChanged(4); });

    _speed8xAction = _speedMenu->addAction(tr("8x (Extreme)"));
    _speed8xAction->setCheckable(true);
    _speedGroup->addAction(_speed8xAction);
    connect(_speed8xAction, &QAction::triggered, this, [this]() { emit speedMultiplierChanged(8); });

    _speed16xAction = _speedMenu->addAction(tr("16x (Insane)"));
    _speed16xAction->setCheckable(true);
    _speedGroup->addAction(_speed16xAction);
    connect(_speed16xAction, &QAction::triggered, this, [this]() { emit speedMultiplierChanged(16); });

    _speedMenu->addSeparator();

    // Turbo Mode (max speed)
    _turboModeAction = _speedMenu->addAction(tr("Turbo Mode (Max Speed)"));
    // Not bare Tab: it is the file managers' panel-switch key (Wild Commander,
    // NedoOS), so a guest session silently turned turbo - and its audio mute -
    // on within seconds. Tab belongs to the guest
    _turboModeAction->setStatusTip(tr("Toggle maximum speed (no sync); unavailable while TTD is recording"));
    _turboModeAction->setCheckable(true);
    connect(_turboModeAction, &QAction::triggered, this, &MenuManager::turboModeToggled);
}

void MenuManager::createMachineMenu()
{
    _machineMenu = _menuBar->addMenu(tr("&Machine"));
    _machineModelGroup = new QActionGroup(this);
    _machineModelGroup->setExclusive(true);

    // The machines grouped family -> machine -> RAM size (MachineCatalog, the tree every surface reads): a submenu per
    // family, a machine with several RAM sizes a submenu of them; a level with one entry is skipped (Sprinter is an
    // entry of its own). Only what this build can create (Config::IsModelCreatable, a variant's libraries)
    const auto addMachineAction = [this](QMenu* menu, const MachineEntry& machine, uint32_t ram, const QString& text) {
        QAction* action = menu->addAction(text);
        action->setCheckable(true);
        _machineModelGroup->addAction(action);
        const QString name = QString::fromStdString(machine.name);
        const QString title = QString::fromStdString(MachineCatalog::Title(machine, ram));
        if (machine.kind == MachineKind::ZXPoly)
        {
            // Four synchronized machines, started bare (File -> Open ZX-Poly... loads an edition)
            action->setData(name);
            action->setStatusTip(tr("Switch to ZX-Poly: four synchronized %1 machines").arg(QString::fromStdString(machine.baseModel)));
            _zxpolyConfigurationActions.push_back(action);
            connect(action, &QAction::triggered, this, [this, name]() {
                if (_currentModelShortName != name)
                    emit zxpolyConfigurationRequested(name);
            });
            return;
        }
        const QString key = QString("%1:%2").arg(name).arg(ram);  // "MODEL:RAM", as the model switch parses it
        action->setData(key);
        action->setStatusTip(machine.description.empty() ? tr("Switch to %1").arg(title)
                                                         : QString::fromStdString(machine.description));
        (machine.kind == MachineKind::Variant ? _machineVariantActions : _machineModelActions).push_back(action);
        connect(action, &QAction::triggered, this, [this, key]() {
            if (key != _currentModelShortName)
                emit machineModelChangeRequested(key);
        });
    };
    // The RAM sizes of a machine into a menu: "128K", "512K"... (the machine's title is the menu's)
    const auto addRamActions = [&addMachineAction](QMenu* menu, const MachineEntry& machine) {
        for (const uint32_t ram : machine.ramSizesKb)
            addMachineAction(menu, machine, ram, QString("%1K").arg(ram));
    };

    // The running configuration, read only: the check mark sits in a submenu, this says it at a glance
    _currentMachineAction = _machineMenu->addAction(tr("No machine"));
    _currentMachineAction->setEnabled(false);
    _machineMenu->addSeparator();

    for (const MachineFamily& family : MachineCatalog::Creatable())
    {
        const QString familyTitle = QString::fromStdString(family.title);
        if (family.machines.size() == 1 && family.machines.front().ramSizesKb.size() == 1)
        {
            const MachineEntry& machine = family.machines.front();
            addMachineAction(_machineMenu, machine, machine.defaultRamKb, QString::fromStdString(machine.title));
            continue;
        }
        QMenu* familyMenu = _machineMenu->addMenu(familyTitle);
        _machineFamilyMenus.push_back(familyMenu);
        if (family.machines.size() == 1)
        {
            addRamActions(familyMenu, family.machines.front());
            continue;
        }
        for (const MachineEntry& machine : family.machines)
        {
            const QString title = QString::fromStdString(machine.title);
            if (machine.ramSizesKb.size() == 1)
                addMachineAction(familyMenu, machine, machine.ramSizesKb.front(), title);
            else
                addRamActions(familyMenu->addMenu(title), machine);
        }
    }
    // The current machine's family and machine submenus are shown bold: the check mark is inside them
    connect(_machineMenu, &QMenu::aboutToShow, this, [this]() {
        for (QMenu* familyMenu : _machineFamilyMenus)
        {
            bool familyCurrent = false;
            for (QAction* action : familyMenu->actions())
            {
                bool current = action->isChecked();
                if (QMenu* sub = action->menu())
                {
                    current = false;
                    for (QAction* ramAction : sub->actions())
                        current = current || ramAction->isChecked();
                    QFont font = action->font();
                    font.setBold(current);
                    action->setFont(font);
                }
                familyCurrent = familyCurrent || current;
            }
            QFont font = familyMenu->menuAction()->font();
            font.setBold(familyCurrent);
            familyMenu->menuAction()->setFont(font);
        }
    });

    // Set default selection (first entry)
    if (!_machineModelActions.empty())
    {
        _machineModelActions[0]->setChecked(true);
        _currentModelShortName = _machineModelActions[0]->data().toString();
    }

    _machineMenu->addSeparator();

    // The machine's buses, slots and cards (ZX-bus slots): plug / remove / options, a change restarts the machine
    _slotsWindowAction = _machineMenu->addAction(tr("S&lots..."));
    _slotsWindowAction->setStatusTip(tr("Show/hide the slots window: buses, slots and cards; plug, remove, options"));
    _slotsWindowAction->setCheckable(true);
    _slotsWindowAction->setChecked(false);
    connect(_slotsWindowAction, &QAction::triggered, this, &MenuManager::slotsWindowToggled);
    // Quick plugs per connector, swap the ports, reset the hand-made choices (controller manager ui-ux.md §8); the
    // main window fills it each time it opens
    _machineControllersMenu = _machineMenu->addMenu(tr("C&ontrollers"));
    _machineControllersMenu->setStatusTip(tr("Plug a joystick into a connector, swap the joystick ports"));
    // The running state into another open instance or a new machine of a model, in memory (model what-if W0b); the main
    // window fills it each time it opens
    _machineTransferMenu = _machineMenu->addMenu(tr("Transfer S&tate To"));
    _machineTransferMenu->setStatusTip(tr("Move this machine's running state into another open instance or a new machine"));

    _machineMenu->addSeparator();

    // MNI - the Scorpion "magic button" (design: 2026-09-07-scorpion-zs256-clone,
    // Task 6): NMI with the Shadow Monitor paged into #0000 so the handler at
    // #0066 executes monitor code; plain NMI on other models.
    _mniAction = _machineMenu->addAction(tr("&MNI (NMI + Service Monitor)"));
    _mniAction->setStatusTip(tr("Non-maskable interrupt into the service monitor (plain NMI on other models)"));
    connect(_mniAction, &QAction::triggered, this, &MenuManager::mniRequested);

    // The Profi boards' front-panel TURBO switch (7 MHz; on the v3 a loaded floppy head holds 3.5 MHz). Enabled only
    // on a machine that has it; recorded by TTD like a key
    _frontPanelTurboAction = _machineMenu->addAction(tr("&TURBO Switch"));
    _frontPanelTurboAction->setStatusTip(tr("The Profi front-panel TURBO switch: 7 MHz while on"));
    _frontPanelTurboAction->setCheckable(true);
    _frontPanelTurboAction->setEnabled(false);
    connect(_frontPanelTurboAction, &QAction::triggered, this, &MenuManager::frontPanelTurboToggled);
    _frontPanelCpmAction = _machineMenu->addAction(tr("C&P/M Switch"));
    _frontPanelCpmAction->setStatusTip(tr("The Profi v5 front-panel CP/M switch: holds port #DFFD at #00 while on"));
    _frontPanelCpmAction->setCheckable(true);
    _frontPanelCpmAction->setEnabled(false);
    connect(_frontPanelCpmAction, &QAction::triggered, this, &MenuManager::frontPanelCpmToggled);
    connect(_machineMenu, &QMenu::aboutToShow, this, [this]() { updateFrontPanelSwitches(_activeEmulator.lock()); });

    _machineMenu->addSeparator();

    // Fast tape loading trap (LD-BYTES $0556 hook — design:
    // docs/inprogress/2026-08-30-fast-tape-loading). When on, vanilla ROM
    // tape blocks load instantly; custom loaders fall back to full signal
    // emulation. Checked state mirrors the runtime 'fasttape' feature of the
    // active instance (synced in updateMenuStates).
    _tapeTrapsAction = _machineMenu->addAction(tr("&Fast Tape Loading"));
    _tapeTrapsAction->setStatusTip(tr("Serve vanilla ROM tape loads instantly (custom loaders use signal emulation)"));
    _tapeTrapsAction->setCheckable(true);
    connect(_tapeTrapsAction, &QAction::triggered, this, &MenuManager::tapeTrapsToggled);

    // Turbo tape loading (design: docs/inprogress/2026-09-04-turbo-tape-loading).
    // While the tape signal path plays, the machine runs unthrottled (turbo
    // mode) so blocks the trap cannot serve — headerless, custom-timed, pulse
    // streams — still load at warp speed. Warp ends with the read-gap
    // watchdog, end-of-tape or any stop. Checked state mirrors the runtime
    // 'turbotape' feature (synced in updateMenuStates).
    _turboTapeAction = _machineMenu->addAction(tr("Tur&bo Tape Loading"));
    _turboTapeAction->setStatusTip(tr("Run at warp speed while a tape signal is playing (custom loaders included)"));
    _turboTapeAction->setCheckable(true);
    connect(_turboTapeAction, &QAction::triggered, this, &MenuManager::turboTapeToggled);

    // Fast disk loading (design: docs/inprogress/2026-09-16-fast-disk-loading).
    // FDC timing compression and TR-DOS ROM read-loop traps.
    _fastDiskAction = _machineMenu->addAction(tr("Fast &Disk Loading"));
    _fastDiskAction->setStatusTip(tr("FDC timing compression and TR-DOS ROM traps for instant floppy disk operations"));
    _fastDiskAction->setCheckable(true);
    connect(_fastDiskAction, &QAction::triggered, this, &MenuManager::fastDiskToggled);

    // TR-DOS disk autostart (design: docs/inprogress/2026-09-18-trdos-autostart).
    // Opening a disk resets straight into TR-DOS and starts it. Hold Shift while dropping to only mount.
    _autostartDisksAction = _machineMenu->addAction(tr("&Autostart Disks"));
    _autostartDisksAction->setStatusTip(
        tr("Opening a TR-DOS disk quick-resets into TR-DOS and runs it (hold Shift while dropping to only mount)"));
    _autostartDisksAction->setCheckable(true);
    _autostartDisksAction->setChecked(true);
    connect(_autostartDisksAction, &QAction::triggered, this, &MenuManager::autostartDisksToggled);

    // Video memory contention (design: docs/inprogress/2026-09-28-m1-contention). Mirrors the
    // 'contention' feature (synced in updateMenuStates); only the 48K / 128K / +2 / +2A / +3 have it
    _machineMenu->addSeparator();
    _contentionAction = _machineMenu->addAction(tr("Memory &Contention"));
    _contentionAction->setStatusTip(
        tr("The CPU waits for the screen fetches on the 48K / 128K / +2 / +2A / +3 and the Profi, and ULA snow on the "
           "48K / 128K / +2 (no effect on other machines); fixed while TTD records or replays"));
    _contentionAction->setCheckable(true);
    _contentionAction->setChecked(true);
    connect(_contentionAction, &QAction::triggered, this, &MenuManager::contentionToggled);

    // Game mode: the 'lowlatency' feature (synced in updateMenuStates; Steam Deck Game Mode turns it on)
    _lowLatencyAction = _machineMenu->addAction(tr("&Low Latency (Game Mode)"));
    _lowLatencyAction->setStatusTip(
        tr("Show each frame as soon as it is made and shorten the sound path; off keeps picture and sound in step"));
    _lowLatencyAction->setCheckable(true);
    connect(_lowLatencyAction, &QAction::triggered, this, &MenuManager::lowLatencyToggled);

    // Where the host keyboard goes ([INPUT] HostKeyboard=): the ZX matrix, the PS/2
    // keyboard controller (ZX-Evo AVR, ATM Turbo 2+), both
    _hostKeyboardMenu = _machineMenu->addMenu(tr("Host &Keyboard"));
    _hostKeyboardMenu->setStatusTip(tr("Where host keys go: the ZX keyboard matrix, the PS/2 keyboard controller, or both"));
    _hostKeyboardGroup = new QActionGroup(this);
    _hostKeyboardGroup->setExclusive(true);
    const struct
    {
        const char* route;
        QString text;
        QString tip;
    } routes[] = {
        {"auto", tr("&Auto"), tr("Both where the machine has a PS/2 keyboard controller, the matrix elsewhere")},
        {"matrix", tr("ZX &Matrix"), tr("Only the Spectrum keyboard matrix")},
        {"ps2", tr("&PS/2 Controller"), tr("Only the PC keyboard on the machine's PS/2 controller")},
        {"both", tr("&Both"), tr("The matrix and the PS/2 controller at once")},
    };
    for (const auto& r : routes)
    {
        QAction* action = _hostKeyboardMenu->addAction(r.text);
        action->setCheckable(true);
        action->setData(QString::fromLatin1(r.route));
        action->setStatusTip(r.tip);
        _hostKeyboardGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, action] { emit hostKeyboardRouteRequested(action->data().toString()); });
    }
#ifdef Q_OS_MACOS
    // The Command key stays with the host unless asked for (QSettings Keyboard/MacCommandKey)
    _hostKeyboardMenu->addSeparator();
    _commandKeyToGuestAction = _hostKeyboardMenu->addAction(tr("Pass &Command as Win Key"));
    _commandKeyToGuestAction->setStatusTip(
        tr("Send the Command key to the machine as the PC Win (GUI) key; off, Command is a host key and "
           "Command shortcuts send nothing to the machine"));
    _commandKeyToGuestAction->setCheckable(true);
    connect(_commandKeyToGuestAction, &QAction::triggered, this, &MenuManager::commandKeyToGuestToggled);
#endif
    connect(_machineMenu, &QMenu::aboutToShow, this, &MenuManager::machineMenuAboutToShow);
}

void MenuManager::setHostKeyboardRoute(const QString& route, const QString& effective, bool ps2Controller,
                                       const QString& controller)
{
    if (!_hostKeyboardGroup)
        return;
    for (QAction* action : _hostKeyboardGroup->actions())
    {
        const QString name = action->data().toString();
        action->setChecked(name.compare(route, Qt::CaseInsensitive) == 0);
        // Without a PS/2 controller only the matrix is there to choose
        action->setEnabled(ps2Controller || name == "auto" || name == "matrix");
    }
    // The controller by name when it has one (Profi: "PROFI-XT firmware 1.27" / "PROFI-XT table")
    if (controller.isEmpty())
        _hostKeyboardMenu->setTitle(tr("Host &Keyboard (%1)").arg(effective.toLower()));
    else
        _hostKeyboardMenu->setTitle(tr("Host &Keyboard (%1: %2)").arg(effective.toLower(), controller));
}

void MenuManager::setCommandKeyToGuestChecked(bool checked)
{
    if (_commandKeyToGuestAction)
        _commandKeyToGuestAction->setChecked(checked);
}

void MenuManager::setAutostartDisksChecked(bool checked)
{
    if (_autostartDisksAction)
    {
        _autostartDisksAction->setChecked(checked);
    }
}

void MenuManager::updateMachineModelSelection(std::shared_ptr<Emulator> activeEmulator)
{
    // The read-only "current configuration" entry and the window title follow the running machine
    const QString current = activeEmulator ? QString::fromStdString(MachineCatalog::TitleOf(*activeEmulator)) : QString();
    if (_currentMachineAction)
        _currentMachineAction->setText(current.isEmpty() ? tr("No machine") : current);
    if (current != _currentMachineTitle)
    {
        _currentMachineTitle = current;
        emit currentMachineChanged(current);
    }

    if (!activeEmulator)
        return;

    // Get current model from emulator context
    EmulatorContext* ctx = activeEmulator->GetContext();
    if (!ctx)
        return;

    MEM_MODEL currentModel = ctx->config.mem_model;
    uint32_t currentRam = ctx->config.ramsize;

    // A machine variant (TS-Conf + VDAC2): its own entry, not the base model's
    const MachineIdentity identity = EmulatorManager::GetMachineIdentity(*activeEmulator);
    if (!identity.Variant.empty())
    {
        for (QAction* action : _machineVariantActions)
        {
            if (action->data().toString().section(':', 0, 0) == QString::fromStdString(identity.Variant))
            {
                action->setChecked(true);
                _currentModelShortName = action->data().toString();
                return;
            }
        }
    }

    // A ZX-Poly master: the configuration of its base model
    if (identity.ZXPoly)
    {
        for (QAction* action : _zxpolyConfigurationActions)
        {
            const ZXPolyGroup::Configuration* configuration =
                ZXPolyGroup::FindConfiguration(action->data().toString().toStdString());
            const TMemModel* base = configuration ? Config::FindModelByShortName(configuration->baseModel) : nullptr;
            if (base != nullptr && base->Model == currentModel)
            {
                action->setChecked(true);
                _currentModelShortName = action->data().toString();
                return;
            }
        }
    }

    // Find and check the matching action (format: "MODEL:RAM")
    for (QAction* action : _machineModelActions)
    {
        QString data = action->data().toString();
        QStringList parts = data.split(':');
        if (parts.size() != 2)
            continue;

        QString modelName = parts[0];
        uint32_t ram = parts[1].toUInt();

        // Find model info to get the MEM_MODEL enum
        EmulatorManager* manager = EmulatorManager::GetInstance();
        if (manager)
        {
            std::vector<TMemModel> models = manager->GetAvailableModels();
            for (const auto& model : models)
            {
                if (QString::fromUtf8(model.ShortName) == modelName &&
                    model.Model == currentModel && ram == currentRam)
                {
                    action->setChecked(true);
                    _currentModelShortName = data;
                    return;
                }
            }
        }
    }
}

void MenuManager::createDebugMenu()
{
    _debugMenu = _menuBar->addMenu(tr("&Debug"));

    // Debugger: the embedded window, or a separate debugger over this window's emulator through the WebAPI
    QMenu* debuggerMenu = _debugMenu->addMenu(tr("&Debugger"));

    // The embedded window. Hidden at start; while hidden the emulator runs without
    // debug instrumentation (see MainWindow::handleDebuggerVisibilityChanged)
    _debuggerAction = debuggerMenu->addAction(tr("&Embedded"));
    _debuggerAction->setStatusTip(tr("Show/hide the debugger window (debug features are active only while it is shown)"));
    _debuggerAction->setCheckable(true);
    _debuggerAction->setChecked(false);
    connect(_debuggerAction, &QAction::triggered, this, &MenuManager::debuggerToggled);

    // The separate ones (debuggers/README.md), each a program of its own beside unreal-qt: grayed out when the build
    // has no WebAPI or the program is not there
    const auto addExternal = [this, debuggerMenu](const QString& text, const char* program, const QString& tip) {
        QAction* action = debuggerMenu->addAction(text);
        const QString name = QLatin1String(program);
#ifdef ENABLE_WEBAPI_AUTOMATION
        const bool available = !ExternalDebuggers::Binary(name).isEmpty();
        action->setStatusTip(available ? tip : tr("%1 is not beside unreal-qt in this build").arg(name));
#else
        const bool available = false;
        action->setStatusTip(tr("This build has no WebAPI: %1 has nothing to connect to").arg(name));
#endif
        action->setEnabled(available);
        connect(action, &QAction::triggered, this, [this, name]() { emit externalDebuggerRequested(name); });
        return action;
    };
    addExternal(tr("e&Cat"), ExternalDebuggers::kEcat,
                tr("Start eCat3's debugger (unreal-debugger) over this emulator: a tab per processor, dumps, devices"));
    addExternal(tr("Unreal &TUI"), ExternalDebuggers::kTui,
                tr("Start the classic UnrealSpeccy debugger (unreal-tui-debugger) over this emulator"));
    _tuiTsConfDebuggerAction =
        addExternal(tr("Unreal TUI, TS-&Conf"), ExternalDebuggers::kTuiTsConf,
                    tr("Start the TS-Conf debugger (unreal-tui-debugger-tsconf) over this emulator: PC history, the "
                       "TS-Conf registers"));
    _tuiTsConfDebuggerAction->setVisible(false);

    // FT812 line budget (line-budget-metrics.md §3.3): exists only while the active
    // machine has the VDAC2 card (TSL-VDAC2); hidden, not grayed out, otherwise
    _ft812DebugAction = _debugMenu->addAction(tr("&FT812 Debug"));
    _ft812DebugAction->setStatusTip(tr("Show/hide the VDAC2 card's FT812 line budget: each screen line's cost against the clocks it has"));
    _ft812DebugAction->setCheckable(true);
    _ft812DebugAction->setChecked(false);
    _ft812DebugAction->setVisible(false);
    connect(_ft812DebugAction, &QAction::triggered, this, &MenuManager::ft812DebugToggled);

    _debugMenu->addSeparator();

    // Step In
    _stepInAction = _debugMenu->addAction(tr("Step &In"));
    _stepInAction->setStatusTip(tr("Execute one instruction"));
    connect(_stepInAction, &QAction::triggered, this, &MenuManager::stepInRequested);

    // Step Over
    _stepOverAction = _debugMenu->addAction(tr("Step &Over"));
    _stepOverAction->setStatusTip(tr("Execute instruction, skip calls"));
    connect(_stepOverAction, &QAction::triggered, this, &MenuManager::stepOverRequested);

    // Step Out
    _stepOutAction = _debugMenu->addAction(tr("Step O&ut"));
    _stepOutAction->setStatusTip(tr("Execute until return from current function"));
    connect(_stepOutAction, &QAction::triggered, this, &MenuManager::stepOutRequested);

    // Run to Cursor: the line of the disassembly's cursor (click a line); a breakpoint on the way stops it
    _runToCursorAction = _debugMenu->addAction(tr("Run to &Cursor"));
    _runToCursorAction->setStatusTip(tr("Execute until the line under the disassembly's cursor"));
    connect(_runToCursorAction, &QAction::triggered, this, &MenuManager::runToCursorRequested);

    _debugMenu->addSeparator();

    // Toggle Breakpoint
    _toggleBreakpointAction = _debugMenu->addAction(tr("&Toggle Breakpoint"));
    _toggleBreakpointAction->setStatusTip(
        tr("Toggle an execution breakpoint at the disassembly cursor (at PC while the debugger is hidden)"));
    connect(_toggleBreakpointAction, &QAction::triggered, this, &MenuManager::toggleBreakpointRequested);

    // Clear All Breakpoints
    _clearAllBreakpointsAction = _debugMenu->addAction(tr("&Clear All Breakpoints"));
    _clearAllBreakpointsAction->setStatusTip(tr("Remove all your breakpoints"));
    connect(_clearAllBreakpointsAction, &QAction::triggered, this, &MenuManager::clearAllBreakpointsRequested);

    // Show Breakpoints
    _showBreakpointsAction = _debugMenu->addAction(tr("Show &Breakpoints..."));
    _showBreakpointsAction->setStatusTip(tr("Show the breakpoint list and editor"));
    connect(_showBreakpointsAction, &QAction::triggered, this, &MenuManager::showBreakpointsRequested);

    _debugMenu->addSeparator();

    // Show Registers
    _showRegistersAction = _debugMenu->addAction(tr("Show &Registers"));
    _showRegistersAction->setStatusTip(tr("Show the debugger with the CPU registers in focus"));
    connect(_showRegistersAction, &QAction::triggered, this, &MenuManager::showRegistersRequested);

    // Show Memory
    _showMemoryAction = _debugMenu->addAction(tr("Show &Memory"));
    _showMemoryAction->setStatusTip(tr("Show the debugger with the memory view in focus"));
    connect(_showMemoryAction, &QAction::triggered, this, &MenuManager::showMemoryRequested);

    // Show GS Timeline: the debugger's twin timeline strip (both CPUs on one clock) while a sound card with a CPU is
    // fitted; opt-in, off by default, kept in the settings (TwinTimelineSettings). Off: nothing recorded or read
    _debugMenu->addAction(TwinTimelineSettings::Instance().CreateAction(_debugMenu));

    // Metadata: what the debugger takes from the program's profile, the analysis and the user's marks, and the labels;
    // global switches, kept in the settings (MetadataSettings; the GUI plane's metadata.set)
    _debugMenu->addSeparator();
    QMenu* metadataMenu = _debugMenu->addMenu(tr("Meta&data"));
    struct MetadataItem
    {
        MetadataSettings::Switch which;
        QString text;
        QString tip;
    };
    const MetadataItem metadataItems[] = {
        {MetadataSettings::Switch::Metadata, tr("&Use Metadata"),
         tr("Use what is known about the program (its profile, the analysis, your marks); off: the debugger as "
            "without it, the labels aside")},
        {MetadataSettings::Switch::Regions, tr("Disassembly &Regions"),
         tr("Data as db rows and the known instruction starts in the disassembly")},
        {MetadataSettings::Switch::Colours, tr("Memory &Colours"),
         tr("The memory view coloured by the kind of each block, with its legend")},
        {MetadataSettings::Switch::Notes, tr("&Notes and Tooltips"),
         tr("The blocks' descriptions and the comments in the disassembly and the tooltips")},
        {MetadataSettings::Switch::Labels, tr("&Labels"), tr("The labels in the disassembly and the tooltips")},
        {MetadataSettings::Switch::Source, tr("&Source Lines"),
         tr("The source lines of the loaded debug info (sjasmplus .sld / .lst) in the disassembly; lines whose bytes "
            "in memory are not the build's are marked")},
    };
    QList<QPair<QAction*, MetadataSettings::Switch>> metadataActions;
    for (const MetadataItem& item : metadataItems)
    {
        if (item.which == MetadataSettings::Switch::Labels)
            metadataMenu->addSeparator();
        QAction* action = metadataMenu->addAction(item.text);
        action->setCheckable(true);
        action->setStatusTip(item.tip);
        const MetadataSettings::Switch which = item.which;
        connect(action, &QAction::triggered, this, [which](bool on) { MetadataSettings::Instance().Set(which, on); });
        metadataActions.append({action, which});
    }
    // The states as set (from here, a control surface, a script); a part grayed out while Use Metadata is off
    const auto syncMetadata = [metadataActions]() {
        const MetadataSettings& settings = MetadataSettings::Instance();
        for (const auto& [action, which] : metadataActions)
        {
            action->setChecked(settings.IsOn(which));
            action->setEnabled(which == MetadataSettings::Switch::Metadata ||
                               which == MetadataSettings::Switch::Labels ||
                               which == MetadataSettings::Switch::Source ||
                               settings.IsOn(MetadataSettings::Switch::Metadata));
        }
    };
    syncMetadata();
    connect(&MetadataSettings::Instance(), &MetadataSettings::changed, metadataMenu, syncMetadata);

    // Time Travel: the black box (D29) - every machine this window creates keeps
    // recording its last minutes; turbo and a host speed above 1x stay free (it
    // stops while they run). Off by default; saved in the settings
    _debugMenu->addSeparator();
    QMenu* timeTravelMenu = _debugMenu->addMenu(tr("Time &Travel"));
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
    _blackBoxAction = timeTravelMenu->addAction(tr("Always Record (&Black Box)"));
    _blackBoxAction->setCheckable(true);
    _blackBoxAction->setChecked(settings.value(QStringLiteral("TimeTravel/BlackBox"), false).toBool());
    _blackBoxAction->setStatusTip(tr("Keep recording the last minutes of every machine this window creates; it steps "
                                     "aside while turbo or a host speed above 1x runs"));
    connect(_blackBoxAction, &QAction::toggled, this, [this](bool on) {
        QSettings s(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
        s.setValue(QStringLiteral("TimeTravel/BlackBox"), on);
        emit blackBoxToggled(on);
    });
    _blackBoxMinutesMenu = timeTravelMenu->addMenu(tr("Keep &Last"));
    QActionGroup* minutesGroup = new QActionGroup(_blackBoxMinutesMenu);
    const int savedMinutes = settings.value(QStringLiteral("TimeTravel/BlackBoxMinutes"), 5).toInt();
    for (const int minutes : {1, 2, 5, 10, 30})
    {
        QAction* action = _blackBoxMinutesMenu->addAction(tr("%n minute(s)", nullptr, minutes));
        action->setCheckable(true);
        action->setChecked(minutes == savedMinutes);
        minutesGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, minutes]() {
            QSettings s(QSettings::IniFormat, QSettings::UserScope, "Unreal", "Unreal-NG");
            s.setValue(QStringLiteral("TimeTravel/BlackBoxMinutes"), minutes);
            emit blackBoxMinutesChanged(minutes);
        });
    }
}

void MenuManager::createToolsMenu()
{
    _toolsMenu = _menuBar->addMenu(tr("&Tools"));

    // Settings
    _settingsAction = _toolsMenu->addAction(tr("&Settings..."));
    _settingsAction->setStatusTip(tr("Configure emulator settings"));
    _settingsAction->setEnabled(false);  // TODO: Implement settings dialog

    _toolsMenu->addSeparator();

    // INT Parameters
    _intParametersAction = _toolsMenu->addAction(tr("&INT Parameters..."));
    _intParametersAction->setStatusTip(tr("Configure interrupt timing parameters"));
    connect(_intParametersAction, &QAction::triggered, this, &MenuManager::intParametersRequested);

    // Audio Settings
    _audioSettingsAction = _toolsMenu->addAction(tr("&Audio Settings..."));
    _audioSettingsAction->setStatusTip(tr("Configure audio DSP: punch, FIR filter, room simulation"));
    connect(_audioSettingsAction, &QAction::triggered, this, &MenuManager::audioSettingsRequested);

    // Temporal Effects Settings (works for both GPU and software rendering)
    _temporalEffectsAction = _toolsMenu->addAction(tr("&Temporal Effects..."));
    _temporalEffectsAction->setStatusTip(tr("Configure frame blending for gigascreen smoothing"));
    connect(_temporalEffectsAction, &QAction::triggered, this, &MenuManager::temporalEffectsRequested);

    // Video Synchronization: the step in effect and the interpolation's work, live
    _videoSyncWindowAction = _toolsMenu->addAction(tr("&Video Synchronization..."));
    _videoSyncWindowAction->setStatusTip(tr("Show how the frames reach the display: VRR, the display rate or "
                                            "interpolation, and what the interpolation does"));
    connect(_videoSyncWindowAction, &QAction::triggered, this, &MenuManager::videoSyncWindowRequested);

    // HUD Settings
    _hudSettingsAction = _toolsMenu->addAction(tr("&HUD Settings..."));
    _hudSettingsAction->setStatusTip(tr("Configure which HUD notifications to display"));
    connect(_hudSettingsAction, &QAction::triggered, this, &MenuManager::hudSettingsRequested);

    // Host game controllers (docs/inprogress/2026-10-17-controller-manager/ui-ux.md §8)
    _controllersAction = _toolsMenu->addAction(tr("C&ontrollers..."));
    _controllersAction->setStatusTip(tr("Game pads and joysticks: what they drive on this machine, and their bindings"));
    connect(_controllersAction, &QAction::triggered, this, &MenuManager::controllersRequested);

    // Companion clients: devices paired to act as the user's hands (docs/inprogress/2026-10-16-companion-client)
    _companionsAction = _toolsMenu->addAction(tr("&Companions..."));
    _companionsAction->setStatusTip(tr("Devices paired to control the emulator for you; revoke them here"));
    connect(_companionsAction, &QAction::triggered, this, &MenuManager::companionsRequested);

    // The Stream Deck companion: its daemon's supervision, pairing, decks (docs/inprogress/2026-10-19-streamdeck-integration)
    _streamDeckAction = _toolsMenu->addAction(tr("Stream &Deck..."));
    _streamDeckAction->setStatusTip(tr("The Stream Deck daemon: when it starts, its pairing, its decks' brightness"));
    connect(_streamDeckAction, &QAction::triggered, this, &MenuManager::streamDeckRequested);

    _toolsMenu->addSeparator();

    // Tape Manager Window (design §9.2 — checkable show/hide, hidden until
    // first opened; lives in Tools beside the other auxiliary windows, r7)
    _tapeManagerAction = _toolsMenu->addAction(tr("Tape &Manager"));
    _tapeManagerAction->setStatusTip(tr("Show/hide tape manager window"));
    _tapeManagerAction->setCheckable(true);
    _tapeManagerAction->setChecked(false);
    connect(_tapeManagerAction, &QAction::triggered, this, &MenuManager::tapeManagerToggled);

    // Media panel: every slot (floppy drives, SD card, ...) through MediaControl
    _mediaPanelAction = _toolsMenu->addAction(tr("M&edia"));
    _mediaPanelAction->setStatusTip(tr("Show/hide the media panel: insert, eject, save and export per drive or card slot"));
    _mediaPanelAction->setCheckable(true);
    _mediaPanelAction->setChecked(false);
    connect(_mediaPanelAction, &QAction::triggered, this, &MenuManager::mediaPanelToggled);

    // Network: ZX-Bus cards, the machine's serial port and what is plugged in,
    // the ZX-Evo AVR firmware, the virtual network, and their live state
    _networkWindowAction = _toolsMenu->addAction(tr("Net&work"));
    _networkWindowAction->setStatusTip(tr("Show/hide the network window: cards, serial port, ESP module, virtual network"));
    _networkWindowAction->setCheckable(true);
    _networkWindowAction->setChecked(false);
    connect(_networkWindowAction, &QAction::triggered, this, &MenuManager::networkWindowToggled);

    // The ZX-MultiSound's MIDI synthesizer as it plays: parts, programs, notes; Panic
    _midiActivityAction = _toolsMenu->addAction(tr("M&IDI Activity"));
    _midiActivityAction->setStatusTip(tr("Show/hide the MIDI activity window: the synthesizer's parts and notes"));
    _midiActivityAction->setCheckable(true);
    _midiActivityAction->setChecked(false);
    connect(_midiActivityAction, &QAction::triggered, this, &MenuManager::midiActivityToggled);
    _trafficWindowAction = _toolsMenu->addAction(tr("Network &traffic"));
    _trafficWindowAction->setStatusTip(tr("Show/hide the network traffic window: frames and socket operations, decode, seek, pcapng"));
    _trafficWindowAction->setCheckable(true);
    _trafficWindowAction->setChecked(false);
    connect(_trafficWindowAction, &QAction::triggered, this, &MenuManager::trafficWindowToggled);

    _toolsMenu->addSeparator();

    // Screenshot of the emulator framebuffer to clipboard. No shortcut: plain
    // F12 must reach the machine (the ZX-Evo AVR turns its short press into a
    // Z80 reset, e.g. the TS-BIOS setup screen's "F12 - exit")
    _screenshotAction = _toolsMenu->addAction(tr("Take &Screenshot"));
    _screenshotAction->setStatusTip(tr("Copy what the emulator window shows to the clipboard"));
    connect(_screenshotAction, &QAction::triggered, this, &MenuManager::screenshotRequested);

    // The whole frame (border included) to a PNG or GIF file: the same screenshot the WebAPI, MCP, CLI, Lua and
    // Python take (core Screenshotter), whatever the window's viewport crop
    _saveScreenshotAction = _toolsMenu->addAction(tr("Save Screenshot &As..."));
    _saveScreenshotAction->setStatusTip(tr("Save the whole emulator frame, border included, to a PNG or GIF file"));
    connect(_saveScreenshotAction, &QAction::triggered, this, &MenuManager::saveScreenshotRequested);

#ifdef ENABLE_RECORDING
    // Recording (widget toggle)
    _videoRecordingAction = _toolsMenu->addAction(tr("&Recording"));
    _videoRecordingAction->setCheckable(true);
    _videoRecordingAction->setStatusTip(tr("Toggle recording panel"));
    connect(_videoRecordingAction, &QAction::toggled, this, &MenuManager::videoRecordingRequested);

    // The full recording dialog: container, codec (H.264 / H.265), 1080p / 1440p / 4K profile, GPU or software
    // encoder, quality, capture region, audio
    _videoRecordingDialogAction = _toolsMenu->addAction(tr("&Video Recording..."));
    _videoRecordingDialogAction->setStatusTip(
        tr("Open the video recording dialog (profiles up to 4K, GPU or software encoder)"));
    connect(_videoRecordingDialogAction, &QAction::triggered, this, &MenuManager::videoRecordingDialogRequested);

    _toolsMenu->addSeparator();

    // Quick Record submenu with preset shortcuts
    _quickRecordMenu = _toolsMenu->addMenu(tr("&Quick Record"));
    _quickRecordMenu->setStatusTip(tr("Quickly start recording with a preset"));

    // The core's presets (capture::RecordingPresets): the same ones every automation plane and the Stream Deck's
    // cap.record_toggle start by id
    for (const capture::RecordingPreset& preset : capture::RecordingPresets())
    {
        QAction* action = _quickRecordMenu->addAction(QString::fromUtf8(preset.title));
        action->setStatusTip(QString::fromUtf8(preset.description));
        const QString id = QString::fromUtf8(preset.id);
        connect(action, &QAction::triggered, this, [this, id]() { emit quickRecordRequested(id); });
    }
#endif
}

void MenuManager::createHelpMenu()
{
    _helpMenu = _menuBar->addMenu(tr("&Help"));

    // Documentation
    _documentationAction = _helpMenu->addAction(tr("&Documentation"));
    _documentationAction->setShortcut(QKeySequence::HelpContents);
    _documentationAction->setStatusTip(tr("View documentation"));
    connect(_documentationAction, &QAction::triggered, []() {
        QMessageBox::information(nullptr, "Documentation",
                                 "Documentation is available at:\n"
                                 "docs/emulator/design/\n\n"
                                 "Key files:\n"
                                 "- speed-control.md - Speed multiplier and turbo mode\n"
                                 "- command-interface.md - CLI commands reference");
    });

    // Keyboard Shortcuts
    _keyboardShortcutsAction = _helpMenu->addAction(tr("&Keyboard Shortcuts"));
    _keyboardShortcutsAction->setStatusTip(tr("View keyboard shortcuts"));
    connect(_keyboardShortcutsAction, &QAction::triggered, []() {
        QMessageBox::information(nullptr, "Keyboard Shortcuts",
                                 tr("Only the platform's standard shortcuts are assigned for now:\n"
                                    "Open, Save snapshot, Quit, Preferences, Help.\n"
                                    "Full Screen: Ctrl+F (Cmd+F on macOS).\n\n"
                                    "Every other command is in the menus."));
    });

    _helpMenu->addSeparator();

    // About
    _aboutAction = _helpMenu->addAction(tr("&About"));
    _aboutAction->setStatusTip(tr("About Unreal Speccy"));
    connect(_aboutAction, &QAction::triggered, [this]() {
        QMessageBox::about(_mainWindow, tr("About Unreal Speccy"),
                           tr("<h3>Unreal Speccy - Next Generation</h3>"
                              "<p>ZX Spectrum emulator</p>"
                              "<p>Version %1 - %2 @ %3</p>"
                              "<p>Built with Qt %4</p>"
                              "<p>&copy; 2026 Unreal Speccy Project</p>")
                               .arg(QLatin1String(buildinfo::kVersion),
                                    QLatin1String(buildinfo::kGitBranch),
                                    QLatin1String(buildinfo::kGitCommit),
                                    QLatin1String(QT_VERSION_STR)));
    });
}

void MenuManager::applyPlatformSpecificSettings()
{
#ifdef Q_OS_MAC
    // macOS uses native menu bar
    _menuBar->setNativeMenuBar(true);
#endif
}

void MenuManager::updateMenuStates(std::shared_ptr<Emulator> activeEmulator)
{
    // Leased for the whole update, the helpers below included: an automation thread may remove the instance or
    // switch its model meanwhile (2026-10-10: a WebAPI model switch freed the WD1793 this read). A retiring
    // instance shows as none
    const Emulator::ContextLease lease = activeEmulator ? activeEmulator->LeaseContext() : Emulator::ContextLease{};
    if (!lease)
        activeEmulator = nullptr;

    // Store weak reference to active emulator (for future queries)
    _activeEmulator = activeEmulator;

    // Query state directly from emulator - single source of truth!
    bool emulatorExists = (activeEmulator != nullptr);
    bool isRunning = emulatorExists && activeEmulator->IsRunning();
    bool isPaused = emulatorExists && activeEmulator->IsPaused();

    // Debug -> FT812 Debug: only for a machine with the VDAC2 card
    if (_ft812DebugAction)
        _ft812DebugAction->setVisible(emulatorExists && Ft812DebugWindow::Offered(activeEmulator->GetContext()));
    // Debug -> Debugger -> Unreal TUI, TS-Conf: it attaches to TS-Conf machines only
    if (_tuiTsConfDebuggerAction)
        _tuiTsConfDebuggerAction->setVisible(emulatorExists && lease->config.mem_model == MM_TSL);

    // File menu - Save Snapshot requires active emulator
    _saveSnapshotMenu->setEnabled(emulatorExists);
    updateSaveSnapshotMenu(activeEmulator);
    
    // File menu - Save Disk menu and actions
    bool hasDiskLoaded = false;
    bool isDiskDirty = false;
    if (emulatorExists)
    {
        EmulatorContext* context = activeEmulator->GetContext();
        if (context && context->pBetaDisk)
        {
            FDD* drive = context->pBetaDisk->getDrive();
            if (drive)
                drive->WithDisk([&](const DiskImage* image) {  // the image may be released meanwhile
                    hasDiskLoaded = image != nullptr;
                    isDiskDirty = image && image->isDirty();
                });
        }
    }
    
    // Enable/disable the entire Save Disk submenu based on disk presence
    _saveDiskMenu->setEnabled(hasDiskLoaded);
    
    // Update Save Disk action text and state based on dirty status
    if (hasDiskLoaded)
    {
        // Update menu text: show asterisk when dirty
        if (isDiskDirty)
        {
            _saveDiskAction->setText(tr("Save Disk *"));
        }
        else
        {
            _saveDiskAction->setText(tr("Save Disk"));
        }
        
        // Save Disk only enabled when there are unsaved changes
        _saveDiskAction->setEnabled(isDiskDirty);
        
        // Save As options always available when disk is loaded
        _saveDiskTRDAction->setEnabled(true);
        _saveDiskSCLAction->setEnabled(true);
        _saveDiskUDIAction->setEnabled(true);
    }
    else
    {
        // Reset to default text when no disk loaded
        _saveDiskAction->setText(tr("Save Disk"));
        _saveDiskAction->setEnabled(false);
        _saveDiskTRDAction->setEnabled(false);
        _saveDiskSCLAction->setEnabled(false);
    }

    // Run menu states
    _startAction->setEnabled(!emulatorExists);         // Start only when no emulator
    _pauseAction->setEnabled(isRunning && !isPaused);  // Pause when running
    _resumeAction->setEnabled(isPaused);               // Resume when paused (even if IsRunning() is false)
    _stopAction->setEnabled(emulatorExists);           // Stop when emulator exists
    _resetAction->setEnabled(emulatorExists);          // Reset when emulator exists
    _hardResetAction->setEnabled(emulatorExists);      // Hard reset (power cycle) likewise

    // Speed menu - enabled when emulator exists
    _speedMenu->setEnabled(emulatorExists);

    // Debug menu states
    _stepInAction->setEnabled(!isRunning || isPaused);
    _stepOverAction->setEnabled(!isRunning || isPaused);
    _stepOutAction->setEnabled(emulatorExists && (!isRunning || isPaused));
    _runToCursorAction->setEnabled(emulatorExists && (!isRunning || isPaused));

    // Overscan menu states (Pentagon only)
    // Only update overscan visibility when there's an active emulator
    // Skip update when emulator is null (during transitions) to avoid hiding menu incorrectly
    if (emulatorExists)
    {
        EmulatorContext* context = activeEmulator->GetContext();
        bool isPentagon = (context && context->config.mem_model == MM_PENTAGON);
        bool isOverscanActive = isPentagon && activeEmulator->IsOverscanMode();

        // Lock overscan/viewport controls during recording to prevent mid-recording
        // resolution changes (viewport is captured at recording start)
#ifdef ENABLE_RECORDING
        bool isRecording = context && context->pRecordingManager &&
                           context->pRecordingManager->IsRecording();
#else
        constexpr bool isRecording = false;
#endif

        // Pentagon: show and enable overscan, show viewport when overscan active
        // Non-Pentagon: hide overscan, hide viewport
        // Recording: show but disable overscan/viewport to prevent changes
        _overscanAction->setVisible(isPentagon);
        _overscanAction->setEnabled(isPentagon && !isRecording);
        _overscanAction->setChecked(isOverscanActive);
        // Use menuAction() to control submenu visibility in parent menu
        // (calling setVisible() on QMenu itself can trigger unwanted popup)
        _viewportMenu->menuAction()->setVisible(isPentagon);
        _viewportMenu->setEnabled(isOverscanActive && !isRecording);
    }
    else
    {
        // No emulator: hide Pentagon-only menus
        _overscanAction->setVisible(false);
        _overscanAction->setEnabled(false);
        _viewportMenu->menuAction()->setVisible(false);
        _viewportMenu->setEnabled(false);
    }

    // Machine menu - fast tape loading toggle mirrors the runtime 'fasttape'
    // feature (the trap re-reads it on every LD-BYTES invocation, so only the
    // menu state needs syncing)
    if (emulatorExists)
    {
        EmulatorContext* context = activeEmulator->GetContext();
        FeatureManager* featureManager = context ? context->pFeatureManager : nullptr;

        // The core's own refusal (FeatureManager::refusalReason, Core::CanSetSpeedMultiplier), so the menu never
        // offers what the core rejects: TTD and an RZX playback hold the shortcuts that change what the guest code
        // does (the engine's recording keeps them, their traps are recorded edits)
        auto offered = [featureManager](const char* id) {
            return featureManager && featureManager->refusalReason(id, true).empty();
        };
        const bool rzxPlaying = activeEmulator->IsRzxPlaying();
        const bool timelineBound =
            rzxPlaying || (featureManager && (featureManager->isTtdRecordingActive() || featureManager->isTtdTimelineBound()));
        if (_stopRzxAction)
            _stopRzxAction->setEnabled(rzxPlaying);

        // A held feature reads as off (isEnabled reports the state in effect)
        _tapeTrapsAction->setEnabled(offered(Features::kFastTape));
        _turboTapeAction->setEnabled(offered(Features::kTurboTape));
        if (_fastDiskAction)
        {
            _fastDiskAction->setEnabled(offered(Features::kFastDisk));
            _fastDiskAction->setChecked(featureManager && featureManager->isEnabled(Features::kFastDisk));
        }

        _tapeTrapsAction->setChecked(featureManager && featureManager->isEnabled(Features::kFastTape));
        _turboTapeAction->setChecked(featureManager && featureManager->isEnabled(Features::kTurboTape));

        // Run > Speed: only 1x is offered while a recording (or a history recorded at 1x) holds the host speed; the
        // check mark follows the host speed setting, not the emulated hardware turbo
        if (_turboModeAction)
        {
            _turboModeAction->setEnabled(offered(Features::kTurboMode));
            _turboModeAction->setChecked(featureManager && featureManager->isEnabled(Features::kTurboMode));
        }
        Core* core = context ? context->pCore : nullptr;
        const std::pair<QAction*, uint8_t> speeds[] = {
            {_speed2xAction, 2}, {_speed4xAction, 4}, {_speed8xAction, 8}, {_speed16xAction, 16}};
        for (const auto& [action, multiplier] : speeds)
            action->setEnabled(core && core->CanSetSpeedMultiplier(multiplier));
        if (core)
        {
            switch (core->GetHostSpeedMultiplier())
            {
                case 2: _speed2xAction->setChecked(true); break;
                case 4: _speed4xAction->setChecked(true); break;
                case 8: _speed8xAction->setChecked(true); break;
                case 16: _speed16xAction->setChecked(true); break;
                default: _speed1xAction->setChecked(true); break;
            }
        }

        if (_hudOverlayAction)
        {
            _hudOverlayAction->setChecked(featureManager && featureManager->isEnabled(Features::kHud));
        }

        // Contention changes timing: fixed for a TTD timeline, like the core refuses (FeatureManager::setFeature)
        if (_contentionAction)
        {
            _contentionAction->setEnabled(!timelineBound);
            _contentionAction->setChecked(featureManager && featureManager->isEnabled(Features::kContention));
        }
        if (_lowLatencyAction)
        {
            _lowLatencyAction->setEnabled(featureManager != nullptr);
            _lowLatencyAction->setChecked(featureManager && featureManager->isEnabled(Features::kLowLatency));
        }
    }
    else
    {
        _tapeTrapsAction->setEnabled(false);
        _turboTapeAction->setEnabled(false);
        if (_fastDiskAction)
        {
            _fastDiskAction->setEnabled(false);
            _fastDiskAction->setChecked(false);
        }
        if (_turboModeAction)
        {
            _turboModeAction->setEnabled(false);
            _turboModeAction->setChecked(false);
        }
        if (_hudOverlayAction)
        {
            _hudOverlayAction->setChecked(false);
        }
        if (_contentionAction)
        {
            _contentionAction->setEnabled(false);
        }
        if (_lowLatencyAction)
        {
            _lowLatencyAction->setEnabled(false);
            _lowLatencyAction->setChecked(false);
        }
    }

    updateFrontPanelSwitches(activeEmulator);

    // Update machine model selection
    updateMachineModelSelection(activeEmulator);
}

void MenuManager::updateSaveSnapshotMenu(const std::shared_ptr<Emulator>& activeEmulator)
{
    if (!_saveSnapshotMenu)
        return;
    snapshot::SaveFormats formats;
    if (activeEmulator)
        formats = activeEmulator->SnapshotSaveFormats();
    const std::vector<SaveSnapshotChoices::Choice> choices = SaveSnapshotChoices::Build(formats);
    bool any = false;
    for (const SaveSnapshotChoices::Choice& choice : choices)
    {
        if (choice.format == snapshot::SaveFormat::Nex)
        {
            any = any || choice.enabled;  // offered by the Save Snapshot dialog only
            continue;
        }
        QAction* action = choice.format == snapshot::SaveFormat::Szx   ? _saveSnapshotSZXAction
                          : choice.format == snapshot::SaveFormat::Z80 ? _saveSnapshotZ80Action
                                                                       : _saveSnapshotSNAAction;
        if (!action)
            continue;
        action->setEnabled(choice.enabled);
        action->setStatusTip(choice.tip);
        action->setToolTip(choice.tip);
        any = any || choice.enabled;
    }
    if (_saveSnapshotAction)
    {
        const QString tip = any ? tr("Save the machine to a snapshot file") : QString::fromStdString(formats.view);
        _saveSnapshotAction->setEnabled(any);
        _saveSnapshotAction->setStatusTip(tip);
        _saveSnapshotAction->setToolTip(tip);
    }
}

void MenuManager::updateFrontPanelSwitches(const std::shared_ptr<Emulator>& activeEmulator)
{
    if (!_frontPanelTurboAction)
        return;
    const int turbo = activeEmulator ? activeEmulator->GetFrontPanelSwitch(FrontPanelSwitch::Turbo) : -1;
    _frontPanelTurboAction->setEnabled(turbo >= 0);
    _frontPanelTurboAction->setChecked(turbo > 0);
    const int cpm = activeEmulator ? activeEmulator->GetFrontPanelSwitch(FrontPanelSwitch::Cpm) : -1;
    _frontPanelCpmAction->setEnabled(cpm >= 0);
    _frontPanelCpmAction->setChecked(cpm > 0);
}

void MenuManager::resetViewportSelection()
{
    _viewportSymmetricAction->setChecked(true);
}

void MenuManager::setPictureViewSelection(int mode)
{
    if (mode >= 0 && mode < 3 && _pictureViewActions[mode])
        _pictureViewActions[mode]->setChecked(true);  // setChecked does not emit triggered
}

void MenuManager::setViewportSelection(int presetIndex)
{
    QAction* actions[] = {_viewportFullOverscanAction, _viewportSymmetricAction, _viewportStandardAction,
                          _viewportScreenOnlyAction};
    if (presetIndex >= 0 && presetIndex < 4 && actions[presetIndex])
        actions[presetIndex]->setChecked(true);  // setChecked does not emit triggered
}

void MenuManager::setActiveEmulator(std::shared_ptr<Emulator> emulator)
{
    // Update menu states - must be done on main thread since it modifies UI menus
    // Store the emulator reference for thread-safe access
    _activeEmulator = emulator;

    QMetaObject::invokeMethod(this, [this, emulator]() {
        updateMenuStates(emulator);
    }, Qt::QueuedConnection);
}

void MenuManager::handleEmulatorStateChanged(int id, Message* message)
{
    Q_UNUSED(id);
    Q_UNUSED(message);

    // Ensure we update UI on the main thread
    QMetaObject::invokeMethod(
        this, [this]() { updateMenuStates(_activeEmulator.lock()); }, Qt::QueuedConnection);
}

void MenuManager::handleEmulatorInstanceCreated(int id, Message* message)
{
    Q_UNUSED(id);

    // Handle emulator instance creation - update menu state if we don't have an active emulator
    if (message && message->obj && !_activeEmulator.lock())
    {
        SimpleTextPayload* payload = dynamic_cast<SimpleTextPayload*>(message->obj);
        if (payload)
        {
            std::string createdId = payload->_payloadText;
            auto* emulatorManager = EmulatorManager::GetInstance();
            auto emulator = emulatorManager->GetEmulator(createdId);

            if (emulator)
            {
                // Update menu state on main thread
                QMetaObject::invokeMethod(
                    this, [this, emulator]() {
                        _activeEmulator = emulator;
                        updateMenuStates(emulator);
                    }, Qt::QueuedConnection);
            }
        }
    }
}

void MenuManager::handleFDDDiskChanged(int id, Message* message)
{
    Q_UNUSED(id);

    // Only update if the event is from our active emulator instance
    auto activeEmulator = _activeEmulator.lock();
    if (!activeEmulator || !message || !message->obj)
    {
        return;
    }

    // Check if this event is for our active emulator
    FDDDiskPayload* payload = dynamic_cast<FDDDiskPayload*>(message->obj);
    if (payload)
    {
        // Compare emulator IDs
        std::string activeId = activeEmulator->GetId();
        std::string eventEmulatorId = payload->_emulatorId.toString();
        
        if (activeId == eventEmulatorId)
        {
            // Disk changed in our active emulator - update menu state on main thread
            QMetaObject::invokeMethod(
                this, [this, activeEmulator]() {
                    updateMenuStates(activeEmulator);
                }, Qt::QueuedConnection);
        }
    }
}

void MenuManager::handleSpeedOrFeatureChanged(int id, Message* message)
{
    Q_UNUSED(id);

    auto activeEmulator = _activeEmulator.lock();
    if (!activeEmulator || !message || !message->obj)
        return;

    std::string eventEmulatorId;
    if (auto* feature = dynamic_cast<FeatureChangedPayload*>(message->obj))
        eventEmulatorId = feature->emulatorId.toString();
    else if (auto* speed = dynamic_cast<SpeedChangedPayload*>(message->obj))
        eventEmulatorId = speed->emulatorId.toString();
    else
        return;

    if (eventEmulatorId != activeEmulator->GetId())
        return;

    QMetaObject::invokeMethod(
        this, [this, activeEmulator]() { updateMenuStates(activeEmulator); }, Qt::QueuedConnection);
}

#ifdef ENABLE_RECORDING
void MenuManager::handleRecordingStateChanged(int id, Message* message)
{
    Q_UNUSED(id);

    if (!message || !message->obj)
        return;

    RecordingStatePayload* payload = dynamic_cast<RecordingStatePayload*>(message->obj);
    if (!payload)
        return;

    // Only respond to events from our active emulator
    auto activeEmulator = _activeEmulator.lock();
    if (activeEmulator)
    {
        std::string activeId = activeEmulator->GetId();
        std::string eventEmulatorId = payload->emulatorId.toString();
        if (activeId != eventEmulatorId)
            return;
    }

    // Update recording action state on main thread
    bool isRecording = payload->recording;
    QMetaObject::invokeMethod(
        this, [this, isRecording]() {
            if (_videoRecordingAction)
            {
                _videoRecordingAction->setStatusTip(
                    isRecording ? tr("Recording in progress - click to open panel")
                                : tr("Open recording panel"));
            }
            emit recordingStateChanged(isRecording);
        }, Qt::QueuedConnection);
}
#endif

#include "moc_menumanager.cpp"
