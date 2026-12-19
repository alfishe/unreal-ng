// MSVC: winsock2.h must be included before any header that includes windows.h
#ifdef _MSC_VER
#include <windows.h>
#include <winsock2.h>

#endif

#include <base/featuremanager.h>
#include <emulatormanager.h>
#include <platform.h>

#include "videowall/VideoWallWindow.h"
#include "videowall/TileGridGL.h"
#ifdef ENABLE_RECORDING
#include "videowall/VideowallRecorder.h"
#include "videowall/VideowallRecordingWidget.h"
#endif
#include "3rdparty/message-center/messagecenter.h"
#include "emulator/notifications.h"

#ifdef ENABLE_AUTOMATION
#include <automation/automation.h>
#include <automation/common/guimethods.h>
#endif

#include <QAction>
#include <QActionGroup>
#include <QClipboard>
#include <QFileDialog>
#include <QGuiApplication>
#include <QImage>
#include <QMessageBox>
#include <QRegularExpression>
#include <QStatusBar>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMenuBar>
#include <QMouseEvent>
#include <QScreen>
#include <QShortcut>
#include <QTimer>
#include <QWindow>
#include <QtConcurrent/QtConcurrent>
#include <algorithm>
#include <future>
#include <unordered_set>
#include <vector>

#include "emulator/soundmanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/video/screenshotter.h"
#include "guicontrol/corebridge.h"
#include "guicontrol/host.h"
#include "guicontrol/node.h"
#include "guicontrol/protocol.h"
#include "guicontrol/windowbinding.h"
#include "videowall/EmulatorTile.h"
#include "videowall/TileGrid.h"
#include "videowall/TileGridWrapper.h"

VideoWallWindow::VideoWallWindow(QWidget* parent) : QMainWindow(parent)
{
    _emulatorManager = EmulatorManager::GetInstance();

    setupUI();
    createDefaultPresets();

    _instanceCreatedObserverId = MessageCenter::DefaultMessageCenter().AddObserver(NC_EMULATOR_INSTANCE_CREATED,
        [this](int topic, Message* message) {
            if (!message || !message->obj) return;
            auto* textPayload = dynamic_cast<SimpleTextPayload*>(message->obj);
            if (!textPayload) return;
            std::string emuId = textPayload->_payloadText;
            QMetaObject::invokeMethod(this, [this, emuId]() {
                auto emulator = _emulatorManager->GetEmulator(emuId);
                if (!emulator) return;
                for (const auto& existingId : allEmulatorIds()) {
                    if (existingId == emuId) return;
                }
                if (_useGPU && _tileGridWrapper) {
                    _tileGridWrapper->addEmulator(emulator);
                } else if (_tileGrid) {
                    EmulatorTile* tile = new EmulatorTile(emulator, this);
                    connect(tile, &EmulatorTile::tileClicked, this, &VideoWallWindow::onTileClicked);
                    _tileGrid->addTile(tile);
                    if (_tileGrid->tiles().size() == 1) {
                        bindAudioToTile(tile);
                    }
                }
                publishStatus();
            }, Qt::QueuedConnection);
        });

    _instanceDestroyedObserverId = MessageCenter::DefaultMessageCenter().AddObserver(NC_EMULATOR_INSTANCE_DESTROYED,
        [this](int topic, Message* message) {
            if (!message || !message->obj) return;
            auto* textPayload = dynamic_cast<SimpleTextPayload*>(message->obj);
            if (!textPayload) return;
            const std::string destroyedId = textPayload->_payloadText;

            // Pre-free cut (worker thread, inside RemoveEmulator's drain
            // window): if the destroyed instance feeds our audio path, drop
            // the raw context NOW. Atomic store only - no Qt calls, safe
            // from this thread. The queued handler below finishes the rest.
            {
                std::lock_guard<std::mutex> lock(_audioBindMutex);
                if (!_audioBoundEmulatorId.empty() && _audioBoundEmulatorId == destroyedId)
                {
                    _audioBoundEmulatorId.clear();
                    if (_soundManager)
                        _soundManager->setActiveContext(nullptr);
                }
            }

            QMetaObject::invokeMethod(this, [this, destroyedId]() {
                removeTileForDestroyedEmulator(destroyedId);
            }, Qt::QueuedConnection);
        });

#ifdef ENABLE_AUTOMATION
    // CRITICAL: Get Automation singleton reference immediately (not deferred) so it's guaranteed
    // to exist when destructor runs. This prevents race condition where destructor
    // tries to stop() an uninitialized or garbage pointer.
    _automation = &Automation::GetInstance();
#endif

    // CRITICAL: Defer starting automation until after the Qt event loop is running.
    // On macOS, starting automation threads before app.exec() causes race conditions with
    // CoreText font initialization, leading to SIGSEGV in TBaseFont::CopyOpticalSizeAxis().
    // This single-shot timer fires after the event loop starts, ensuring the application
    // is fully initialized before we spawn threads or access the menu bar.
    QTimer::singleShot(0, this, &VideoWallWindow::initializeAfterEventLoopStart);

    // Debug: Log initial window geometry at startup
    QTimer::singleShot(100, this, [this]() {
        qDebug() << "=== INITIAL WINDOW GEOMETRY AT STARTUP ===";
        qDebug() << "  geometry():" << geometry();
        qDebug() << "  frameGeometry():" << frameGeometry();
        qDebug() << "  windowState():" << windowState();
        qDebug() << "  screen():" << window()->screen()->name();
        qDebug() << "==========================================";
    });

    // Enable mouse tracking for auto-show menu bar in fullscreen
    setMouseTracking(true);
    centralWidget()->setMouseTracking(true);
    _tileGrid->installEventFilter(this);

    resize(800, 600);
    setWindowTitle(tr("Unreal Speccy Video Wall"));

    // One view of TargetState: its active instance is the focused tile's; it moves to the front when a window of the
    // process gets the focus (focus moving to another program changes nothing: targeting.md §3 rule 2)
    _surfaceView = actions::TargetState::Instance().RegisterView(tr("Video wall").toStdString(), "videowall");
    actions::TargetState::Instance().Activated(_surfaceView);
    connect(qApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow* window) {
        if (window != nullptr)
            actions::TargetState::Instance().Activated(_surfaceView);
    });
    _surfaceTimer = new QTimer(this);
    connect(_surfaceTimer, &QTimer::timeout, this, &VideoWallWindow::updateSurfaceView);
    _surfaceTimer->start(200);
}

void VideoWallWindow::updateSurfaceView()
{
    std::shared_ptr<Emulator> focused = focusedEmulator();
    const std::string id = focused ? focused->GetId() : std::string();
    if (id == _surfaceActive)
        return;
    _surfaceActive = id;
    actions::TargetState::Instance().SetActive(_surfaceView, id);
}

VideoWallWindow::~VideoWallWindow()
{
    // Destructors must not throw - wrap everything in try-catch
    try
    {
        // CRITICAL: Remove our MessageCenter observers FIRST. The lambdas
        // capture `this`; at process exit the window dies before the static
        // EmulatorManager teardown, whose ShutdownAllEmulators() posts
        // NC_EMULATOR_INSTANCE_DESTROYED - dispatching that into a freed
        // window crashes on exit. RemoveObserverById waits for in-flight
        // dispatches, so returning here means no observer touches `this` again.
        MessageCenter& shutdownMessageCenter = MessageCenter::DefaultMessageCenter();
        if (_instanceDestroyedObserverId != 0)
            shutdownMessageCenter.RemoveObserverById(NC_EMULATOR_INSTANCE_DESTROYED, _instanceDestroyedObserverId);
        if (_instanceCreatedObserverId != 0)
            shutdownMessageCenter.RemoveObserverById(NC_EMULATOR_INSTANCE_CREATED, _instanceCreatedObserverId);
        // No GUI control client reaches the window from here on: neither the plane's nor the core's (/api/v1/gui)
        GuiPlane::Set(nullptr);
        _guiHost.reset();
        // The view closes: `view:` pins on it fall back to following the focus
        if (_surfaceTimer != nullptr)
            _surfaceTimer->stop();
        _surfaceView.Reset();

        // CRITICAL: Stop automation FIRST, before any Qt objects are destroyed.
        // The automation threads may reference Qt objects, so we must join all threads
        // before the widget destruction begins.
#ifdef ENABLE_AUTOMATION
        if (_automation)
        {
            _automation->stop();
            _automation = nullptr;  // Don't delete - it's a singleton
        }
#endif

        // CRITICAL: Unbind audio BEFORE stopping sound manager.
        // This clears the emulator's audio callback to prevent race conditions
        // where the audio thread accesses emulator memory during destruction.
        if (_audioBoundTile)
        {
            unbindAudioFromTile();
        }

        // Clean up sound manager
        if (_soundManager)
        {
            _soundManager->stop();
            _soundManager->deinit();
            delete _soundManager;
            _soundManager = nullptr;
        }

        ipc::ShmClose(_statusShm);
    }
    catch (const std::exception& e)
    {
        qCritical() << "Exception in VideoWallWindow destructor:" << e.what();
    }
    catch (...)
    {
        qCritical() << "Unknown exception in VideoWallWindow destructor";
    }
}

void VideoWallWindow::setupUI()
{
    _tileGrid = new TileGrid(this);
    setCentralWidget(_tileGrid);

    // Set black background to hide gaps at screen edges
    _tileGrid->setAutoFillBackground(true);
    QPalette pal = _tileGrid->palette();
    pal.setColor(QPalette::Window, Qt::black);
    _tileGrid->setPalette(pal);
}

void VideoWallWindow::initializeAfterEventLoopStart()
{
    // This method is called via QTimer::singleShot(0, ...) from the constructor.
    // At this point, the Qt event loop is running and the window is fully initialized.
    // This eliminates race conditions with CoreText font access on macOS.

#ifdef ENABLE_AUTOMATION
    // Start automation modules (WebAPI, CLI, Python, Lua)
    // The Automation object was created in constructor, we only defer start().
    if (_automation)
    {
        // The GUI control plane's methods on the core's port and MCP (design §4.10): before the start, the MCP tools
        // are made from the catalogue then
        auto methods = std::make_shared<GuiMethods>();
        methods->catalogueJson = guicontrol::corebridge::CatalogueJson;
        methods->call = guicontrol::corebridge::Call;
        GuiPlane::Set(std::move(methods));
        _automation->start();
        qDebug() << "Automation modules started";
    }
#endif  // ENABLE_AUTOMATION
    startGuiControl();

    // Initialize sound manager for audio binding to focused tile
    _soundManager = new AppSoundManager();

    // Device reroute (hotplug / OS default-output change) at a different
    // native rate: republish to the audio-bound tile's emulator so its DRC
    // resampler re-bases the core->device ratio
    connect(_soundManager, &AppSoundManager::deviceReinitialized, this, [this](uint32_t sampleRate) {
        if (_audioBoundTile && _audioBoundTile->emulator())
            _audioBoundTile->emulator()->SetAudioDeviceSampleRate(sampleRate);
    });

    if (_soundManager->init())
    {
        _soundManager->start();
        qDebug() << "Sound manager initialized and started";
    }
    else
    {
        qWarning() << "Failed to initialize sound manager";
    }

#ifdef ENABLE_RECORDING
    // Attach tile grid widget to VideowallRecorder for 50Hz combined Qt buffer capture
    VideowallRecorder::instance().setTargetWidget(_tileGrid);
#endif

    // Now safe to create menus - the window is fully initialized
    // UNREAL_SMOOTH_MOTION: the wall's smooth motion at start (off | blend | interpolate | interpolate-lite)
    if (const QByteArray asked = qgetenv("UNREAL_SMOOTH_MOTION"); !asked.isEmpty())
    {
        smoothmotion::Mode mode = smoothmotion::Mode::Off;
        if (smoothmotion::ParseMode(asked.constData(), mode))
            _smoothMode = mode == smoothmotion::Mode::Auto ? smoothmotion::Mode::InterpolateLite : mode;
        else
            qWarning() << "VideoWall: UNREAL_SMOOTH_MOTION=" << asked
                       << "is not off | blend | interpolate | interpolate-lite";
    }
    createMenus();
    applySmoothMotion();
    publishStatus();
}

void VideoWallWindow::createMenus()
{
    // File menu
    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));

    QAction* exitAction = fileMenu->addAction(tr("E&xit"));
    exitAction->setShortcut(QKeySequence::Quit);
    connect(exitAction, &QAction::triggered, this, &QWidget::close);

    // Emulator menu
    QMenu* emulatorMenu = menuBar()->addMenu(tr("&Emulator"));

    QAction* addTileAction = emulatorMenu->addAction(tr("&Add Tile\tCtrl+N"));
    connect(addTileAction, &QAction::triggered, this, &VideoWallWindow::addEmulatorTile);

    QAction* clearAllAction = emulatorMenu->addAction(tr("&Clear All"));
    connect(clearAllAction, &QAction::triggered, this, &VideoWallWindow::clearAllTiles);

    // View menu
    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));

    QAction* framelessAction = viewMenu->addAction(tr("&Frameless Mode\tF10"));
    framelessAction->setCheckable(true);
    framelessAction->setChecked(false);
    connect(framelessAction, &QAction::triggered, this, &VideoWallWindow::toggleFramelessMode);

    QAction* fullscreenAction = viewMenu->addAction(tr("F&ullscreen Mode\tCtrl+F"));
    fullscreenAction->setCheckable(true);
    fullscreenAction->setChecked(false);
    connect(fullscreenAction, &QAction::triggered, this, &VideoWallWindow::toggleFullscreenMode);

    viewMenu->addSeparator();

    // GPU acceleration toggle
    _gpuAccelerationAction = viewMenu->addAction(tr("&GPU Acceleration"));
    _gpuAccelerationAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G));
    _gpuAccelerationAction->setStatusTip(tr("Use GPU for display rendering (single surface for all tiles)"));
    _gpuAccelerationAction->setCheckable(true);
    _gpuAccelerationAction->setChecked(_useGPU);
    _gpuAccelerationAction->setEnabled(TileGridWrapper::isGPUAvailable());
    connect(_gpuAccelerationAction, &QAction::triggered, this, &VideoWallWindow::handleGpuAccelerationToggled);

    // Smooth motion: the picture between two frames, per tile, on a display that does not run at the machines' rate
    _smoothMenu = viewMenu->addMenu(tr("&Smooth Motion"));
    _smoothMenu->setStatusTip(tr("Draw the picture between two frames on a display that beats with the machines' "
                                 "rate (GPU rendering only)"));
    {
        auto* group = new QActionGroup(_smoothMenu);
        const struct
        {
            smoothmotion::Mode mode;
            QString text, tip;
        } choices[] = {
            {smoothmotion::Mode::Off, tr("&Off"), tr("Every frame as it is: no cost")},
            {smoothmotion::Mode::Blend, tr("&Blend"), tr("A mix of the two frames")},
            {smoothmotion::Mode::InterpolateLite, tr("&Interpolate"),
             tr("The moving layers drawn where they are at the refresh's time (the cheap interpolation)")},
            {smoothmotion::Mode::Interpolate, tr("Interpolate (&full)"),
             tr("The full interpolation: steps down to the cheap one per tile when it is too slow")},
        };
        for (const auto& choice : choices)
        {
            QAction* action = _smoothMenu->addAction(choice.text);
            action->setObjectName(QStringLiteral("smoothMotion_") + smoothmotion::ModeName(choice.mode));
            action->setStatusTip(choice.tip);
            action->setCheckable(true);
            action->setChecked(choice.mode == _smoothMode);
            group->addAction(action);
            connect(action, &QAction::triggered, this, [this, mode = choice.mode] { setSmoothMotion(mode); });
        }
    }
    _smoothMenu->setEnabled(_useGPU);

    viewMenu->addSeparator();

    QAction* screenHQAction = viewMenu->addAction(tr("Toggle Screen &HQ"));
    screenHQAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    connect(screenHQAction, &QAction::triggered, this, &VideoWallWindow::toggleScreenHQForAllTiles);

    // Fast tape loading (LD-BYTES trap) — same wall-wide toggle pattern as
    // Screen HQ: flips the 'fasttape' runtime feature on every tile
    QAction* fastTapeAction = viewMenu->addAction(tr("Toggle &Fast Tape Loading"));
    fastTapeAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    connect(fastTapeAction, &QAction::triggered, this, &VideoWallWindow::toggleFastTapeForAllTiles);

    // Tools menu
    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));

    // Screenshots: per emulator (the focused tile) and global (every emulator, the wall)
    QAction* tileCopyAction = toolsMenu->addAction(tr("Copy &Tile Screenshot"));
    tileCopyAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C));
    tileCopyAction->setStatusTip(tr("Copy the focused tile's frame, border included, to the clipboard"));
    connect(tileCopyAction, &QAction::triggered, this, &VideoWallWindow::handleTileScreenshotToClipboard);

    QAction* tileSaveAction = toolsMenu->addAction(tr("Save Tile Screenshot &As..."));
    tileSaveAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    tileSaveAction->setStatusTip(tr("Save the focused tile's frame, border included, to a PNG or GIF file"));
    connect(tileSaveAction, &QAction::triggered, this, &VideoWallWindow::handleTileScreenshotSaveAs);

    QAction* allSaveAction = toolsMenu->addAction(tr("Save Screenshots of A&ll Emulators..."));
    allSaveAction->setStatusTip(tr("Save the frame of every emulator to a folder, one PNG per emulator"));
    connect(allSaveAction, &QAction::triggered, this, &VideoWallWindow::handleAllScreenshotsSave);

    QAction* wallSaveAction = toolsMenu->addAction(tr("Save &Wall Screenshot As..."));
    wallSaveAction->setStatusTip(tr("Save the wall as it is on the screen, every tile in its place, to a PNG file"));
    connect(wallSaveAction, &QAction::triggered, this, &VideoWallWindow::handleWallScreenshotSaveAs);

#ifdef ENABLE_RECORDING
    toolsMenu->addSeparator();
    QAction* recordAction = toolsMenu->addAction(tr("&Record Video / Audio...\tCtrl+R"));
    recordAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    connect(recordAction, &QAction::triggered, this, &VideoWallWindow::handleVideoRecordingRequested);
#endif

    // Platform-specific shortcut installation
#ifdef Q_OS_WIN
    setupShortcutsWindows();
#elif defined(Q_OS_MAC)
    setupShortcutsMacOS();
#else
    setupShortcutsLinux();
#endif
}

void VideoWallWindow::setupShortcutsWindows()
{
    // Windows hides the menu bar in fullscreen, so QAction shortcuts stop firing.
    // Use Qt::ApplicationShortcut to guarantee delivery regardless of focus or menu visibility.
    auto makeShortcut = [this](QKeySequence key) {
        auto* s = new QShortcut(key, this);
        s->setContext(Qt::ApplicationShortcut);
        return s;
    };

    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_N)), &QShortcut::activated,
            this, &VideoWallWindow::addEmulatorTile);
#ifdef ENABLE_RECORDING
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_R)), &QShortcut::activated,
            this, &VideoWallWindow::handleVideoRecordingRequested);
#endif
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace)), &QShortcut::activated,
            this, &VideoWallWindow::removeLastTile);
    connect(makeShortcut(QKeySequence(Qt::Key_F10)), &QShortcut::activated,
            this, &VideoWallWindow::toggleFramelessMode);
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_F)), &QShortcut::activated,
            this, &VideoWallWindow::toggleFullscreenMode);
    connect(makeShortcut(QKeySequence(Qt::Key_Escape)), &QShortcut::activated,
            this, [this]() { if (_isFullscreen) toggleFullscreenMode(); });
}

void VideoWallWindow::setupShortcutsMacOS()
{
    // macOS: Qt::CTRL maps to the Command (⌘) key, so Ctrl+X below becomes Cmd+X.
    // Qt::WindowShortcut is sufficient — macOS keeps the window active even in fullscreen.
    auto makeShortcut = [this](QKeySequence key) {
        auto* s = new QShortcut(key, this);
        s->setContext(Qt::WindowShortcut);
        return s;
    };

    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_N)), &QShortcut::activated,
            this, &VideoWallWindow::addEmulatorTile);
#ifdef ENABLE_RECORDING
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_R)), &QShortcut::activated,
            this, &VideoWallWindow::handleVideoRecordingRequested);
#endif
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace)), &QShortcut::activated,
            this, &VideoWallWindow::removeLastTile);
    connect(makeShortcut(QKeySequence(Qt::Key_F10)), &QShortcut::activated,
            this, &VideoWallWindow::toggleFramelessMode);
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_F)), &QShortcut::activated,
            this, &VideoWallWindow::toggleFullscreenMode);
    connect(makeShortcut(QKeySequence(Qt::Key_Escape)), &QShortcut::activated,
            this, [this]() { if (_isFullscreen) toggleFullscreenMode(); });
}

void VideoWallWindow::setupShortcutsLinux()
{
    // Linux: menu bar is hidden in fullscreen; use ApplicationShortcut for window-mode keys.
    auto makeShortcut = [this](QKeySequence key) {
        auto* s = new QShortcut(key, this);
        s->setContext(Qt::ApplicationShortcut);
        return s;
    };

    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_N)), &QShortcut::activated,
            this, &VideoWallWindow::addEmulatorTile);
#ifdef ENABLE_RECORDING
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_R)), &QShortcut::activated,
            this, &VideoWallWindow::handleVideoRecordingRequested);
#endif
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace)), &QShortcut::activated,
            this, &VideoWallWindow::removeLastTile);
    connect(makeShortcut(QKeySequence(Qt::Key_F10)), &QShortcut::activated,
            this, &VideoWallWindow::toggleFramelessMode);
    connect(makeShortcut(QKeySequence(Qt::CTRL | Qt::Key_F)), &QShortcut::activated,
            this, &VideoWallWindow::toggleFullscreenMode);
    connect(makeShortcut(QKeySequence(Qt::Key_Escape)), &QShortcut::activated,
            this, [this]() { if (_isFullscreen) toggleFullscreenMode(); });
}

void VideoWallWindow::showScreenshotMessage(const QString& text)
{
    statusBar()->showMessage(text, 5000);
}

std::shared_ptr<Emulator> VideoWallWindow::focusedEmulator() const
{
    if (_useGPU && _tileGridWrapper)
    {
        if (auto emulator = _tileGridWrapper->emulatorAt(_tileGridWrapper->focusedIndex()))
            return emulator;
    }
    else if (_tileGrid)
    {
        for (EmulatorTile* tile : _tileGrid->tiles())
        {
            if (tile && tile->hasFocus())
                return tile->emulator();
        }
        if (_audioBoundTile)
            return _audioBoundTile->emulator();
    }
    return tileCount() == 1 ? emulatorAt(0) : nullptr;
}

/// Take the emulator's frame with the core Screenshotter: the whole presented frame, as every surface does
static ScreenshotResult TakeEmulatorScreenshot(const std::shared_ptr<Emulator>& emulator, ScreenshotFormat format,
                                               const std::string& saveTo = std::string())
{
    ScreenshotOptions options;  // the whole frame, the presented one
    options.format = format;
    options.saveTo = saveTo;
    return Screenshotter::Take(emulator->GetId(), options);
}

void VideoWallWindow::handleTileScreenshotToClipboard()
{
    const std::shared_ptr<Emulator> emulator = focusedEmulator();
    if (!emulator)
    {
        showScreenshotMessage(tr("Screenshot: click a tile first (no tile has the focus)"));
        return;
    }

    const ScreenshotResult shot = TakeEmulatorScreenshot(emulator, ScreenshotFormat::Png);
    const QImage image = shot.ok ? QImage::fromData(shot.bytes.data(), static_cast<int>(shot.bytes.size()), "PNG") : QImage();
    if (image.isNull())
    {
        showScreenshotMessage(tr("Screenshot failed: %1").arg(QString::fromStdString(shot.errorMessage)));
        return;
    }
    QGuiApplication::clipboard()->setImage(image);
    showScreenshotMessage(tr("Screenshot of %1 copied to clipboard (%2x%3)")
                              .arg(QString::fromStdString(emulator->GetId()))
                              .arg(shot.width)
                              .arg(shot.height));
}

void VideoWallWindow::handleTileScreenshotSaveAs()
{
    const std::shared_ptr<Emulator> emulator = focusedEmulator();
    if (!emulator)
    {
        showScreenshotMessage(tr("Screenshot: click a tile first (no tile has the focus)"));
        return;
    }

    const QString suggested = QDir(QDir::homePath()).filePath(QString("%1.png").arg(QString::fromStdString(emulator->GetId())));
    QString selectedFilter;
    const QString filePath = QFileDialog::getSaveFileName(this, tr("Save Tile Screenshot"), suggested,
                                                          tr("PNG image (*.png);;GIF image (*.gif)"), &selectedFilter);
    if (filePath.isEmpty())
        return;

    const bool gif = filePath.endsWith(".gif", Qt::CaseInsensitive);
    const ScreenshotResult shot =
        TakeEmulatorScreenshot(emulator, gif ? ScreenshotFormat::Gif : ScreenshotFormat::Png, filePath.toStdString());
    if (!shot.ok)
    {
        showScreenshotMessage(tr("Screenshot failed: %1").arg(QString::fromStdString(shot.errorMessage)));
        return;
    }
    showScreenshotMessage(tr("Screenshot saved to %1 (%2x%3)").arg(filePath).arg(shot.width).arg(shot.height));
}

void VideoWallWindow::handleAllScreenshotsSave()
{
    const int count = tileCount();
    if (count == 0)
    {
        showScreenshotMessage(tr("Screenshot: there are no emulators on the wall"));
        return;
    }

    const QString folder = QFileDialog::getExistingDirectory(this, tr("Save Screenshots of All Emulators"), QDir::homePath());
    if (folder.isEmpty())
        return;

    // One file per emulator: the tile's number (its place on the wall) and the emulator's id
    int saved = 0;
    QStringList failed;
    for (int index = 0; index < count; ++index)
    {
        const std::shared_ptr<Emulator> emulator = emulatorAt(index);
        if (!emulator)
            continue;

        QString name = QString::fromStdString(emulator->GetId());
        name.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
        const QString path = QDir(folder).filePath(QString("%1-%2.png").arg(index + 1, 3, 10, QChar('0')).arg(name));
        const ScreenshotResult shot = TakeEmulatorScreenshot(emulator, ScreenshotFormat::Png, path.toStdString());
        if (shot.ok)
            ++saved;
        else
            failed << QString("%1: %2").arg(name, QString::fromStdString(shot.errorMessage));
    }

    if (failed.isEmpty())
        showScreenshotMessage(tr("%1 screenshots saved to %2").arg(saved).arg(folder));
    else
        QMessageBox::warning(this, tr("Screenshots"),
                             tr("%1 of %2 screenshots saved to %3.\n\nFailed:\n%4")
                                 .arg(saved).arg(count).arg(folder, failed.join("\n")));
}

void VideoWallWindow::handleWallScreenshotSaveAs()
{
    QWidget* wall = (_useGPU && _tileGridWrapper) ? _tileGridWrapper->widget() : static_cast<QWidget*>(_tileGrid);
    if (!wall)
    {
        showScreenshotMessage(tr("Screenshot: there is no wall"));
        return;
    }

    const QString suggested = QDir(QDir::homePath()).filePath("videowall.png");
    const QString filePath = QFileDialog::getSaveFileName(this, tr("Save Wall Screenshot"), suggested, tr("PNG image (*.png)"));
    if (filePath.isEmpty())
        return;

    // The CPU grid paints into grab(); the GPU grid is a GL window in a container that grab() shows empty: its
    // framebuffer is read back
    TileGridGL* gpuGrid = (_useGPU && _tileGridWrapper) ? _tileGridWrapper->gpuGrid() : nullptr;
    const QImage image = gpuGrid ? gpuGrid->grabFramebuffer() : wall->grab().toImage();
    if (image.isNull() || !image.save(filePath, "PNG"))
    {
        showScreenshotMessage(tr("Screenshot failed: %1 could not be written").arg(filePath));
        return;
    }
    showScreenshotMessage(tr("Wall screenshot saved to %1 (%2x%3)").arg(filePath).arg(image.width()).arg(image.height()));
}

#ifdef ENABLE_RECORDING
void VideoWallWindow::handleVideoRecordingRequested()
{
    if (_recordingWidget)
    {
        _recordingWidget->close();
        return;
    }

    VideowallRecordingWidget* widget = new VideowallRecordingWidget(nullptr);
    widget->setAttribute(Qt::WA_DeleteOnClose);
    widget->setWindowFlags(Qt::Tool | Qt::Window);
    widget->show();
    widget->raise();
    widget->activateWindow();
    _recordingWidget = widget;
}
#endif

void VideoWallWindow::createDefaultPresets()
{
    // Presets are configuration snapshots that can be recalled
    // For now, presets are planned for future implementation
    // They would store: tile count, layout, loaded snapshots per tile
    qDebug() << "Default presets not yet implemented";
}

void VideoWallWindow::addEmulatorTile()
{
    // GPU mode: use TileGridWrapper
    if (_useGPU && _tileGridWrapper)
    {
        std::shared_ptr<Emulator> emulator = _emulatorManager->CreateEmulator("Pentagon", LoggerLevel::LogError);
        if (emulator)
        {
            emulator->DebugOff();

            auto* featureManager = emulator->GetFeatureManager();
            if (featureManager)
            {
                featureManager->setFeature(Features::kSoundGeneration, false);
                featureManager->setFeature(Features::kSoundHQ, false);
                featureManager->setFeature(Features::kScreenHQ, _screenHQEnabled);
                featureManager->setFeature(Features::kFastTape, _fastTapeEnabled);
            }

            emulator->StartAsync();
            _tileGridWrapper->addEmulator(emulator);

            // Establish sync source on first tile
            if (_tileGridWrapper->emulatorCount() == 1 && _soundManager)
            {
                if (auto* fm = emulator->GetFeatureManager())
                {
                    fm->setFeature(Features::kSoundGeneration, true);
                    fm->setFeature(Features::kSoundHQ, true);
                }
                emulator->SetAudioCallback(_soundManager, &AppSoundManager::audioCallback,
                                           _soundManager->occupancyCell(), _soundManager->deviceDescriptor());
                emulator->SetAudioDeviceSampleRate(_soundManager->deviceSampleRate());
                _soundManager->setActiveContext(emulator->GetContext());
                {
                    std::lock_guard<std::mutex> lock(_audioBindMutex);
                    _audioBoundEmulatorId = emulator->GetUUID().toString();
                }
                _audioBoundIndex = 0;
            }
        }
        publishStatus();
        return;
    }

    // CPU mode: use TileGrid
    if (!_tileGrid)
        return;

    if (_singleSyncMode && !_tileGrid->tiles().empty() && _tileGrid->tiles().front()->emulator())
    {
        auto primaryEmulator = _tileGrid->tiles().front()->emulator();
        EmulatorTile* tile = new EmulatorTile(primaryEmulator, this);
        tile->setSynchronousMode(true);
        connect(tile, &EmulatorTile::tileClicked, this, &VideoWallWindow::onTileClicked);
        _tileGrid->addTile(tile);
        publishStatus();
        return;
    }

    std::shared_ptr<Emulator> emulator = _emulatorManager->CreateEmulator("Pentagon", LoggerLevel::LogError);

    if (emulator)
    {
        emulator->DebugOff();

        auto* featureManager = emulator->GetFeatureManager();
        if (featureManager)
        {
            featureManager->setFeature(Features::kSoundGeneration, false);
            featureManager->setFeature(Features::kSoundHQ, false);
            featureManager->setFeature(Features::kScreenHQ, _screenHQEnabled);
            featureManager->setFeature(Features::kFastTape, _fastTapeEnabled);
        }

        emulator->StartAsync();

        EmulatorTile* tile = new EmulatorTile(emulator, this);
        connect(tile, &EmulatorTile::tileClicked, this, &VideoWallWindow::onTileClicked);
        _tileGrid->addTile(tile);

        if (_tileGrid->tiles().size() == 1)
        {
            bindAudioToTile(tile);
        }
    }
    publishStatus();
}

void VideoWallWindow::removeEmulatorTile(int index)
{
    const auto& tiles = _tileGrid->tiles();
    if (index < 0 || index >= static_cast<int>(tiles.size()))
    {
        qDebug() << "Invalid tile index:" << index;
        return;
    }

    EmulatorTile* tile = tiles[index];
    std::shared_ptr<Emulator> emulator = tile->emulator();

    // Unbind audio if removing the audio-bound tile
    if (tile == _audioBoundTile)
    {
        unbindAudioFromTile();
    }

    // Remove from grid
    _tileGrid->removeTile(tile);

    // Destroy emulator
    if (emulator)
    {
        _emulatorManager->RemoveEmulator(emulator->GetUUID());
    }

    // Rebind audio to another tile if available
    const auto& remainingTiles = _tileGrid->tiles();
    if (!_audioBoundTile && !remainingTiles.empty())
    {
        bindAudioToTile(remainingTiles.front());
    }

    qDebug() << "Removed tile at index" << index;
    publishStatus();
}

void VideoWallWindow::removeLastTile()
{
    const auto& tiles = _tileGrid->tiles();
    if (tiles.empty())
    {
        qDebug() << "No tiles to remove";
        return;
    }

    // Get last tile
    EmulatorTile* lastTile = tiles.back();
    std::shared_ptr<Emulator> emulator = lastTile->emulator();

    // Unbind audio if removing the audio-bound tile
    if (lastTile == _audioBoundTile)
    {
        unbindAudioFromTile();
    }

    // Remove from grid
    _tileGrid->removeTile(lastTile);

    // Destroy emulator
    _emulatorManager->RemoveEmulator(emulator->GetUUID());

    // Rebind audio to another tile if available
    const auto& remainingTiles = _tileGrid->tiles();
    if (!_audioBoundTile && !remainingTiles.empty())
    {
        bindAudioToTile(remainingTiles.front());
    }

    qDebug() << "Removed last tile:" << QString::fromStdString(emulator->GetUUID());
    publishStatus();
}

void VideoWallWindow::clearAllTiles()
{
    clearGrid();
}

void VideoWallWindow::loadPreset(const QString& presetName)
{
    // Presets would load a saved configuration from disk
    // For now, this is planned for future implementation
    qDebug() << "loadPreset not yet implemented:" << presetName;
}

void VideoWallWindow::savePreset(const QString& presetName)
{
    // Presets would save current configuration to disk
    // For now, this is planned for future implementation
    qDebug() << "savePreset not yet implemented:" << presetName;
}

void VideoWallWindow::keyPressEvent(QKeyEvent* event)
{
    QMainWindow::keyPressEvent(event);
}

void VideoWallWindow::keyReleaseEvent(QKeyEvent* event)
{
    // Key events routed to focused tile via EmulatorTile::keyReleaseEvent
    // The tile with focus receives events directly from Qt
    QMainWindow::keyReleaseEvent(event);
}

void VideoWallWindow::mouseMoveEvent(QMouseEvent* event)
{
    // In fullscreen mode, show menu when mouse is near top of screen
    if (_isFullscreen && event->position().y() < MENU_TRIGGER_ZONE_HEIGHT)
    {
        menuBar()->show();

        // Reset auto-hide timer
        if (!_menuAutoHideTimer)
        {
            _menuAutoHideTimer = new QTimer(this);
            _menuAutoHideTimer->setSingleShot(true);
            connect(_menuAutoHideTimer, &QTimer::timeout, this, [this]() {
                // Only hide if still in fullscreen and mouse is not over menu
                if (_isFullscreen && !menuBar()->underMouse())
                {
                    menuBar()->hide();
                }
            });
        }
        _menuAutoHideTimer->stop();  // Reset timer while mouse is at top
    }
    else if (_isFullscreen && menuBar()->isVisible() && !menuBar()->underMouse())
    {
        // Mouse moved away from top - start auto-hide timer
        if (_menuAutoHideTimer)
        {
            _menuAutoHideTimer->start(MENU_AUTO_HIDE_DELAY_MS);
        }
    }

    QMainWindow::mouseMoveEvent(event);
}

void VideoWallWindow::closeEvent(QCloseEvent* event)
{
    // If closing while in fullscreen, exit fullscreen first to restore native OS window state
    if (_isFullscreen)
    {
        toggleFullscreenMode();
    }

    // Pre-stop and clear all emulator tiles before window teardown to prevent thread deadlocks
    // Drop the audio context first - clearAllTiles frees the instances, and the
    // sound manager must not keep pointing into freed memory afterwards.
    if (_soundManager)
    {
        _soundManager->setActiveContext(nullptr);
        {
            std::lock_guard<std::mutex> lock(_audioBindMutex);
            _audioBoundEmulatorId.clear();
        }
    }
    if (_tileGrid)
    {
        _tileGrid->clearAllTiles();
    }

    QMainWindow::closeEvent(event);
}

bool VideoWallWindow::eventFilter(QObject* watched, QEvent* event)
{
    // Catch mouse moves from child widgets (tiles) to trigger menu show/hide
    if (event->type() == QEvent::MouseMove && _isFullscreen)
    {
        QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
        QPoint globalPos = mouseEvent->globalPosition().toPoint();
        QPoint localPos = mapFromGlobal(globalPos);

        if (localPos.y() < MENU_TRIGGER_ZONE_HEIGHT)
        {
            menuBar()->show();
            if (_menuAutoHideTimer)
            {
                _menuAutoHideTimer->stop();
            }
        }
        else if (menuBar()->isVisible() && !menuBar()->underMouse())
        {
            if (_menuAutoHideTimer && !_menuAutoHideTimer->isActive())
            {
                _menuAutoHideTimer->start(MENU_AUTO_HIDE_DELAY_MS);
            }
        }
    }

    return QMainWindow::eventFilter(watched, event);
}

void VideoWallWindow::toggleFramelessMode()
{
    if (_windowMode == WindowMode::Frameless)
    {
        // Restore previous windowed state
        _windowMode = WindowMode::Windowed;
        // Exiting frameless - restore to windowed
        _windowMode = WindowMode::Windowed;

        // Restore window flags and frame
        setWindowFlags(Qt::Window);

        // Restore geometry BEFORE show
        if (_savedGeometry.isValid())
        {
            qDebug() << "Restoring geometry from frameless:" << _savedGeometry;
            setGeometry(_savedGeometry);

            // LOCK the geometry - prevent TileGrid from resizing window
            setFixedSize(_savedGeometry.size());
        }
        show();

        // Calculate optimal layout for RESTORED window size and apply it
        QTimer::singleShot(100, this, [this]() {
            // Unlock geometry first
            setMinimumSize(0, 0);
            setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);

            // Apply auto-layout for restored window size
            calculateAndApplyOptimalLayout(_savedGeometry.size());
            qDebug() << "Frameless → windowed: auto-layout applied for" << _savedGeometry.size();
        });
    }
    else
    {
        // Entering frameless - save current geometry FIRST
        qDebug() << "BEFORE entering frameless:";
        qDebug() << "  Current windowState():" << windowState();
        qDebug() << "  geometry():" << geometry();
        qDebug() << "  SAVED _savedGeometry:" << geometry();

        _savedGeometry = geometry();

        // Enter frameless mode
        _windowMode = WindowMode::Frameless;
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);

        QScreen* screen = window()->screen();
        showNormal();

        // Calculate layout after window state change
        QTimer::singleShot(100, this, [this, screen]() {
            calculateAndApplyOptimalLayout(screen->size());
            qDebug() << "Windowed → frameless:" << _tileGrid->tiles().size();
        });
    }
    publishGuiState();
}

void VideoWallWindow::toggleFullscreenMode()
{
    // Platform-specific fullscreen handling (from unreal-qt)
#ifdef Q_OS_WIN
    toggleFullscreenWindows();
#elif defined(Q_OS_MAC)
    toggleFullscreenMacOS();
#elif defined(Q_OS_LINUX)
    toggleFullscreenLinux();
#endif
    publishGuiState();
}

void VideoWallWindow::toggleFullscreenMacOS()
{
    if (windowState() & Qt::WindowFullScreen)
    {
        // Exiting fullscreen
        _windowMode = WindowMode::Windowed;
        _isFullscreen = false;

        // Note: Sound stays disabled - user explicitly disabled it for performance

        // Prevent horizontal transition from fullscreen to desktop (macOS)
        setWindowFlags(Qt::Window);

        // Restore geometry BEFORE show
        if (_savedGeometry.isValid())
        {
            qDebug() << "Restoring geometry:" << _savedGeometry;
            setGeometry(_savedGeometry);

            // LOCK the geometry - prevent TileGrid from resizing window
            setFixedSize(_savedGeometry.size());
        }
        else
        {
            qDebug() << "WARNING: _savedGeometry is invalid!";
        }
        showNormal();

        // Smart resize after window state change
        QTimer::singleShot(100, this, [this]() {
            // Unlock geometry first
            setMinimumSize(0, 0);
            setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);

            // Intelligently resize grid (removes only excess tiles)
            resizeGridIntelligently(_savedGeometry.size());
            qDebug() << "Fullscreen → windowed: resized to" << _savedGeometry.size();
        });
    }
    else
    {
        // Entering fullscreen - save current geometry FIRST
        qDebug() << "BEFORE entering fullscreen:";
        qDebug() << "  Current windowState():" << windowState();
        qDebug() << "  geometry():" << geometry();
        qDebug() << "  frameGeometry():" << frameGeometry();
        qDebug() << "  screen():" << window()->screen()->name();

        _savedGeometry = geometry();
        qDebug() << "  SAVED _savedGeometry:" << _savedGeometry;

        _savedEmulatorIds = allEmulatorIds();

        _windowMode = WindowMode::Fullscreen;
        _isFullscreen = true;

        // Note: Sound already disabled at emulator creation in addEmulatorTile()

        QScreen* screen = window()->screen();
        showFullScreen();

        // Smart resize after fullscreen transition
        QTimer::singleShot(100, this, [this, screen]() {
            resizeGridIntelligently(screen->size());
            qDebug() << "Windowed → fullscreen:" << tileCount() << "tiles";
        });
    }
}

void VideoWallWindow::toggleFullscreenWindows()
{
    if (windowState() & Qt::WindowFullScreen)
    {
        // Exiting fullscreen
        _windowMode = WindowMode::Windowed;
        _isFullscreen = false;

        // Note: Sound stays disabled - user explicitly disabled it for performance

        // Restore window flags (remove frameless)
        setWindowFlags(windowFlags() & ~Qt::FramelessWindowHint);

        // Show menu bar again
        menuBar()->show();

        // Show normal first
        showNormal();

        // Restore geometry
        if (_savedGeometry.isValid())
        {
            setGeometry(_savedGeometry);
        }

        // Stop any in-progress async batch creation before restoring saved state
        if (_batchTimer && _batchTimer->isActive())
        {
            _batchTimer->stop();
            _pendingEmulators = 0;
        }

        // Restore emulators after window state change
        QTimer::singleShot(100, this, [this]() {
            restoreSavedEmulators();
            qDebug() << "Fullscreen → windowed (restored" << _savedEmulatorIds.size() << "tiles)";
        });
    }
    else
    {
        // Entering fullscreen
        _savedGeometry = geometry();
        _savedEmulatorIds = allEmulatorIds();

        _windowMode = WindowMode::Fullscreen;
        _isFullscreen = true;

        // Note: Sound already disabled at emulator creation in addEmulatorTile()

        // Add frameless hint for Windows fullscreen
        setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
        setWindowState(Qt::WindowNoState);

        // Hide menu bar for cleaner fullscreen
        menuBar()->hide();

        QScreen* screen = window()->screen();
        showFullScreen();

        // Calculate layout after fullscreen transition
        QTimer::singleShot(100, this, [this, screen]() {
            calculateAndApplyOptimalLayout(screen->size());
            qDebug() << "Windowed → fullscreen:" << tileCount() << "tiles";
        });
    }
}

void VideoWallWindow::toggleFullscreenLinux()
{
    if (windowState() & Qt::WindowFullScreen)
    {
        // Exiting fullscreen
        _windowMode = WindowMode::Windowed;
        _isFullscreen = false;

        // Tell TileGrid we're exiting fullscreen so it can use size constraints again
        setGridFullscreenMode(true);

        // Note: Sound stays disabled - user explicitly disabled it for performance

        // Show the menu bar again
        menuBar()->show();

        showNormal();

        // Restore geometry and tiles after window state change is complete
        QRect savedGeom = _savedGeometry;  // Copy for lambda capture
        QTimer::singleShot(100, this, [this, savedGeom]() {
            setGridFullscreenMode(true);

            if (savedGeom.isValid())
            {
                qDebug() << "Restoring geometry to:" << savedGeom;
                resize(savedGeom.size());
                move(savedGeom.topLeft());
            }

            // Resize grid to fit window - keeps tiles that fit, disposes the rest
            resizeGridIntelligently(size());

            // Re-enable TileGrid size constraints now that we're done resizing
            setGridFullscreenMode(false);

            qDebug() << "Fullscreen → windowed (" << tileCount() << "tiles)";
        });
    }
    else
    {
        // Entering fullscreen
        _savedGeometry = geometry();
        qDebug() << "Saved geometry before fullscreen:" << _savedGeometry;
        _savedEmulatorIds = allEmulatorIds();

        _windowMode = WindowMode::Fullscreen;
        _isFullscreen = true;

        // Tell TileGrid we're in fullscreen so it skips setMinimumSize() calls
        setGridFullscreenMode(true);

        // Note: Sound already disabled at emulator creation in addEmulatorTile()

        QScreen* screen = window()->screen();

        // Hide menu bar for cleaner fullscreen
        menuBar()->hide();

        showFullScreen();

        // Calculate layout after fullscreen transition is complete
        QTimer::singleShot(200, this, [this, screen]() {
            if (windowState() & Qt::WindowFullScreen)
            {
                calculateAndApplyOptimalLayout(screen->size());
                qDebug() << "Windowed → fullscreen:" << tileCount() << "tiles";
            }
            else
            {
                qDebug() << "Fullscreen transition failed - not in fullscreen state";
            }
        });
    }
}

void VideoWallWindow::calculateAndApplyOptimalLayout(QSize screenSize)
{
    clearAllTiles();

    // Calculate grid dynamically from screen size and configured tile size
    auto layout = TileLayoutManager::getFullscreenLayout(screenSize.width(), screenSize.height());
    int tilesWide = layout.cols;
    int tilesHigh = layout.rows;
    int total = layout.totalTiles;

    qDebug() << "Grid (dynamic):" << tilesWide << "×" << tilesHigh << "=" << total << "tiles"
             << "(" << TILE_WIDTH << "x" << TILE_HEIGHT << "px each) for" << screenSize;

    // Set explicit grid dimensions so TileGrid uses screen-based layout
    _tileGrid->setGridDimensions(tilesWide, tilesHigh);

    createEmulatorsAsync(total);
}

void VideoWallWindow::createEmulatorsAsync(int total)
{
    _pendingEmulators = total;

    if (!_batchTimer)
    {
        _batchTimer = new QTimer(this);
        connect(_batchTimer, &QTimer::timeout, this, &VideoWallWindow::createNextBatch);
    }

    qDebug() << "Starting async creation of" << total << "emulators in batches of" << BATCH_SIZE;
    _batchTimer->start(BATCH_DELAY_MS);
}

void VideoWallWindow::createNextBatch()
{
    if (_pendingEmulators <= 0)
    {
        _batchTimer->stop();
        qDebug() << "Async creation complete:" << _tileGrid->tiles().size() << "emulators created";

        // Bind audio to first tile to establish sync source for frame refresh
        if (!_tileGrid->tiles().empty())
        {
            bindAudioToTile(_tileGrid->tiles().front());
        }
        return;
    }

    int batchSize = std::min(BATCH_SIZE, _pendingEmulators);
    qDebug() << "Creating batch of" << batchSize << "emulators (" << _pendingEmulators << "remaining)";

    for (int i = 0; i < batchSize; i++)
    {
        addEmulatorTile();
        _pendingEmulators--;
    }
}

void VideoWallWindow::resizeGridIntelligently(QSize screenSize)
{
    // Calculate grid dynamically from screen size and configured tile size
    auto layout = TileLayoutManager::getFullscreenLayout(screenSize.width(), screenSize.height());
    int tilesWide = layout.cols;
    int tilesHigh = layout.rows;
    int targetTotal = layout.totalTiles;
    int currentTotal = tileCount();

    qDebug() << "Smart resize: current" << currentTotal << "tiles, target" << targetTotal << "tiles for" << screenSize;

    // GPU mode: simpler path
    if (_useGPU && _tileGridWrapper)
    {
        _tileGridWrapper->setGridDimensions(tilesWide, tilesHigh);

        if (targetTotal > currentTotal)
        {
            for (int i = 0; i < targetTotal - currentTotal; i++)
                addEmulatorTile();
        }
        else if (targetTotal < currentTotal)
        {
            for (int i = 0; i < currentTotal - targetTotal; i++)
                _tileGridWrapper->removeLastEmulator();
        }
        return;
    }

    // CPU mode
    if (!_tileGrid)
        return;

    _tileGrid->setGridDimensions(tilesWide, tilesHigh);

    // In single sync mode: do NOT touch the single emulator instance or unbind audio!
    if (_singleSyncMode)
    {
        if (targetTotal > currentTotal)
        {
            for (int i = 0; i < targetTotal - currentTotal; i++)
                addEmulatorTile();
        }
        else if (targetTotal < currentTotal)
        {
            for (int i = 0; i < currentTotal - targetTotal; i++)
            {
                const auto& tiles = _tileGrid->tiles();
                if (!tiles.empty())
                {
                    EmulatorTile* tile = tiles.back();
                    tile->setEmulator(nullptr);
                    _tileGrid->removeTile(tile, true);
                }
            }
            _tileGrid->updateLayout();
        }
        return;
    }

    if (targetTotal > currentTotal)
    {
        qDebug() << "Adding" << (targetTotal - currentTotal) << "tiles to reach" << targetTotal;
        for (int i = 0; i < targetTotal - currentTotal; i++)
            addEmulatorTile();
    }
    else if (targetTotal < currentTotal)
    {
        int tilesToRemove = currentTotal - targetTotal;
        qDebug() << "Removing" << tilesToRemove << "excess tiles";

        auto tiles = _tileGrid->tiles();

        // Pre-stop all excess emulator threads
        for (int i = 0; i < tilesToRemove; i++)
        {
            int idx = static_cast<int>(tiles.size()) - 1 - i;
            if (idx >= 0 && tiles[idx] && tiles[idx]->emulator())
                _emulatorManager->StopEmulator(tiles[idx]->emulator()->GetUUID());
        }

        for (int i = 0; i < tilesToRemove; i++)
        {
            int lastIndex = tiles.size() - 1;
            if (lastIndex >= 0)
            {
                EmulatorTile* tile = tiles[lastIndex];
                if (tile)
                {
                    if (tile == _audioBoundTile)
                        unbindAudioFromTile();

                    std::string emulatorId;
                    if (tile->emulator())
                        emulatorId = tile->emulator()->GetUUID();

                    tile->prepareForDeletion();

                    if (!emulatorId.empty())
                        _emulatorManager->RemoveEmulator(emulatorId);

                    _tileGrid->removeTile(tile, true);
                    tiles = _tileGrid->tiles();
                }
            }
        }

        if (!_audioBoundTile && !tiles.empty())
        {
            bindAudioToTile(tiles.front());
            qDebug() << "Rebound audio to first remaining tile after removal";
        }
    }
    else
    {
        qDebug() << "Tile count unchanged, updating layout only";
        _tileGrid->updateLayout();
    }
}

void VideoWallWindow::restoreSavedEmulators()
{
    // If there were no saved emulators (went to fullscreen from empty window),
    // resize the grid to fit the restored window instead of removing all tiles
    if (_savedEmulatorIds.empty())
    {
        resizeGridIntelligently(size());
        qDebug() << "No saved emulators - resized grid to fit window:" << tileCount() << "tiles";
        return;
    }

    // GPU mode: remove emulators not in saved set
    if (_useGPU && _tileGridWrapper)
    {
        std::unordered_set<std::string> savedIds(_savedEmulatorIds.begin(), _savedEmulatorIds.end());
        auto currentIds = _tileGridWrapper->emulatorIds();
        int removed = 0;

        for (const auto& id : currentIds)
        {
            if (savedIds.find(id) == savedIds.end())
            {
                _tileGridWrapper->removeEmulator(id);
                removed++;
            }
        }
        qDebug() << "Restored" << _savedEmulatorIds.size() << "emulators, removed" << removed << "excessive";
        return;
    }

    // CPU mode
    if (!_tileGrid)
        return;

    std::unordered_set<std::string> savedIds(_savedEmulatorIds.begin(), _savedEmulatorIds.end());
    auto currentTiles = _tileGrid->tiles();

    std::vector<EmulatorTile*> tilesToRemove;
    for (auto* tile : currentTiles)
    {
        if (!tile || !tile->emulator())
            continue;
        std::string uuid = tile->emulator()->GetUUID();
        if (savedIds.find(uuid) == savedIds.end())
            tilesToRemove.push_back(tile);
    }

    for (EmulatorTile* tile : tilesToRemove)
    {
        if (tile && tile->emulator())
            _emulatorManager->StopEmulator(tile->emulator()->GetUUID());
    }

    for (auto it = tilesToRemove.rbegin(); it != tilesToRemove.rend(); ++it)
    {
        EmulatorTile* tile = *it;
        if (!tile)
            continue;

        if (tile == _audioBoundTile)
            unbindAudioFromTile();

        std::string uuid;
        if (tile->emulator())
            uuid = tile->emulator()->GetUUID();

        tile->prepareForDeletion();

        if (!uuid.empty())
            _emulatorManager->RemoveEmulator(uuid);

        _tileGrid->removeTile(tile, true);
    }

    const auto& remainingTiles = _tileGrid->tiles();
    if (!_audioBoundTile && !remainingTiles.empty())
    {
        bindAudioToTile(remainingTiles.front());
        qDebug() << "Rebound audio to first remaining tile after restore";
    }

    qDebug() << "Restored" << _savedEmulatorIds.size() << "emulators, removed" << tilesToRemove.size() << "excessive";
}

void VideoWallWindow::setSoundForAllTiles(bool enabled)
{
    // Set sound feature for ALL emulator instances in the grid
    int count = tileCount();
    int successCount = 0;

    for (int i = 0; i < count; i++)
    {
        auto emulator = emulatorAt(i);
        if (emulator)
        {
            auto* featureManager = emulator->GetFeatureManager();
            if (featureManager)
            {
                featureManager->setFeature(Features::kSoundGeneration, enabled);
                featureManager->setFeature(Features::kSoundHQ, enabled);
                successCount++;
            }
        }
    }

    qDebug() << "Sound and SoundHQ" << (enabled ? "enabled" : "disabled") << "for" << successCount << "/" << count
             << "tiles";
}

void VideoWallWindow::toggleScreenHQForAllTiles()
{
    // Togglescreen HQ state
    _screenHQEnabled = !_screenHQEnabled;

    // Apply to all existing tiles
    const auto& tiles = _tileGrid->tiles();
    int successCount = 0;

    for (auto* tile : tiles)
    {
        if (tile && tile->emulator())
        {
            auto* featureManager = tile->emulator()->GetFeatureManager();
            if (featureManager)
            {
                featureManager->setFeature(Features::kScreenHQ, _screenHQEnabled);
                successCount++;
            }
        }
    }

    qDebug() << "Screen HQ" << (_screenHQEnabled ? "enabled" : "disabled") << "for" << successCount << "/"
             << tiles.size() << "tiles";
}

void VideoWallWindow::toggleFastTapeForAllTiles()
{
    // Toggle fast tape loading state
    _fastTapeEnabled = !_fastTapeEnabled;

    // Apply to all existing tiles
    const auto& tiles = _tileGrid->tiles();
    int successCount = 0;

    for (auto* tile : tiles)
    {
        if (tile && tile->emulator())
        {
            auto* featureManager = tile->emulator()->GetFeatureManager();
            if (featureManager)
            {
                featureManager->setFeature(Features::kFastTape, _fastTapeEnabled);
                successCount++;
            }
        }
    }

    qDebug() << "Fast tape loading" << (_fastTapeEnabled ? "enabled" : "disabled") << "for" << successCount << "/"
             << tiles.size() << "tiles";
}

void VideoWallWindow::bindAudioToTile(EmulatorTile* tile)
{
    // The focused tile changes with the audio: report it once the focus has settled
    QTimer::singleShot(0, this, &VideoWallWindow::updateSurfaceView);
    if (!_soundManager || !tile || !tile->emulator())
    {
        qWarning() << "VideoWallWindow::bindAudioToTile - Invalid parameters";
        return;
    }

    auto emulator = tile->emulator();

    // Unbind from previous tile if different
    if (_audioBoundTile && _audioBoundTile != tile && _audioBoundTile->emulator())
    {
        auto prevEmulator = _audioBoundTile->emulator();

        // Clear audio callback from previous emulator
        prevEmulator->ClearAudioCallback();

        // Disable sound generation and SoundHQ for previous tile on deselection (saves CPU)
        if (auto* fm = prevEmulator->GetFeatureManager())
        {
            fm->setFeature(Features::kSoundGeneration, false);
            fm->setFeature(Features::kSoundHQ, false);
        }

        qDebug() << "Audio unbound from tile:" << QString::fromStdString(prevEmulator->GetUUID());
    }

    // Enable sound generation AND SoundHQ for selected active tile
    if (auto* fm = emulator->GetFeatureManager())
    {
        fm->setFeature(Features::kSoundGeneration, true);
        fm->setFeature(Features::kSoundHQ, true);
    }

    // Bind audio callback to new emulator
    emulator->SetAudioCallback(_soundManager, &AppSoundManager::audioCallback, _soundManager->occupancyCell(),
                               _soundManager->deviceDescriptor());
    emulator->SetAudioDeviceSampleRate(_soundManager->deviceSampleRate());
    _soundManager->setActiveContext(emulator->GetContext());

    // Record which instance feeds the audio path so the MessageCenter
    // worker can cut it synchronously when that instance is destroyed
    {
        std::lock_guard<std::mutex> lock(_audioBindMutex);
        _audioBoundEmulatorId = emulator->GetUUID().toString();
    }

    _audioBoundTile = tile;
    publishGuiState();

    // In non-singlesync mode, synchronize all rendering on this active emulator
    if (!_singleSyncMode)
    {
        _tileGrid->setSyncEmulatorId(emulator->GetUUID().toString());
    }
    
    qDebug() << "Audio bound to tile (Sound & SoundHQ enabled):" << QString::fromStdString(emulator->GetUUID().toString());
}

/// GPU mode: a click binds the audio to the tile's machine (a click on the bound one unbinds it)
void VideoWallWindow::onGpuTileClicked(int index)
{
    if (index < 0 || !_soundManager)
        return;

    auto emulator = _tileGridWrapper->emulatorAt(index);
    if (!emulator)
        return;

    // Toggle behavior: if clicking already-bound tile, unbind
    if (_audioBoundIndex == index)
    {
        // Unbind current
        emulator->ClearAudioCallback();
        if (auto* fm = emulator->GetFeatureManager())
        {
            fm->setFeature(Features::kSoundGeneration, false);
            fm->setFeature(Features::kSoundHQ, false);
        }
        _audioBoundIndex = -1;
        publishGuiState();
        qDebug() << "Audio unbound from tile" << index;
        return;
    }

    // Unbind from previous
    if (_audioBoundIndex >= 0)
    {
        auto prevEmulator = _tileGridWrapper->emulatorAt(_audioBoundIndex);
        if (prevEmulator)
        {
            prevEmulator->ClearAudioCallback();
            if (auto* fm = prevEmulator->GetFeatureManager())
            {
                fm->setFeature(Features::kSoundGeneration, false);
                fm->setFeature(Features::kSoundHQ, false);
            }
        }
    }

    // Bind to new
    if (auto* fm = emulator->GetFeatureManager())
    {
        fm->setFeature(Features::kSoundGeneration, true);
        fm->setFeature(Features::kSoundHQ, true);
    }
    emulator->SetAudioCallback(_soundManager, &AppSoundManager::audioCallback,
                               _soundManager->occupancyCell(), _soundManager->deviceDescriptor());
    emulator->SetAudioDeviceSampleRate(_soundManager->deviceSampleRate());
    _soundManager->setActiveContext(emulator->GetContext());

    _audioBoundIndex = index;
    _tileGridWrapper->setFocusedIndex(index);
    updateSurfaceView();
    publishGuiState();
    qDebug() << "Audio bound to tile" << index;
}

void VideoWallWindow::onTileClicked(EmulatorTile* tile)
{
    if (_singleSyncMode) return;

    // Toggle behavior: if clicking already-bound tile, unbind (mute / deselect)
    if (_audioBoundTile == tile)
    {
        unbindAudioFromTile();
        // Clear Qt focus so tile loses visual highlight (blue border)
        tile->clearFocus();
    }
    else
    {
        // Clear focus from previous tile if any
        if (_audioBoundTile)
        {
            _audioBoundTile->clearFocus();
        }
        bindAudioToTile(tile);
        // Set focus to show blue border on selected tile
        tile->setFocus();
    }
}

void VideoWallWindow::unbindAudioFromTile()
{
    // The focused tile changes with the audio: report it once the focus has settled
    QTimer::singleShot(0, this, &VideoWallWindow::updateSurfaceView);
    // Clear pointer FIRST to prevent infinite recursion on secondary events
    EmulatorTile* tile = _audioBoundTile;
    _audioBoundTile = nullptr;
    publishGuiState();

    {
        std::lock_guard<std::mutex> lock(_audioBindMutex);
        _audioBoundEmulatorId.clear();
    }

    if (_soundManager)
    {
        _soundManager->setActiveContext(nullptr);
    }

    if (!tile || !tile->emulator())
    {
        return;
    }

    auto emulator = tile->emulator();
    if (emulator)
    {
        // Clear audio callback
        emulator->ClearAudioCallback();

        // Disable sound generation and SoundHQ on deselection (saves CPU)
        if (auto* fm = emulator->GetFeatureManager())
        {
            fm->setFeature(Features::kSoundGeneration, false);
            fm->setFeature(Features::kSoundHQ, false);
        }

        qDebug() << "Audio unbound from tile (Sound & SoundHQ disabled):" << QString::fromStdString(emulator->GetUUID().toString());
    }

    // Keep frame refresh running even when audio is unbound - fall back to first tile
    if (!_singleSyncMode && !_tileGrid->tiles().empty())
    {
        auto* firstTile = _tileGrid->tiles().front();
        if (firstTile && firstTile->emulator())
        {
            _tileGrid->setSyncEmulatorId(firstTile->emulator()->GetUUID().toString());
        }
    }
}

void VideoWallWindow::removeTileForDestroyedEmulator(const std::string& emulatorId)
{
    if (emulatorId.empty())
        return;

    // GPU mode: tiles live inside TileGridWrapper
    if (_useGPU && _tileGridWrapper)
    {
        // Drop the audio binding if it pointed at the destroyed instance.
        // (The worker-side pre-free cut usually beat us to the context; this
        // also clears the index-based GPU bookkeeping.)
        {
            std::lock_guard<std::mutex> lock(_audioBindMutex);
            if (_audioBoundEmulatorId == emulatorId)
            {
                _audioBoundEmulatorId.clear();
                _audioBoundIndex = -1;
                if (_soundManager)
                    _soundManager->setActiveContext(nullptr);
            }
        }

        _tileGridWrapper->removeEmulator(emulatorId);
        publishStatus();
        return;
    }

    if (!_tileGrid)
        return;

    // Find the tile whose emulator was destroyed externally. The Emulator
    // object is still alive here (the tile holds a shared_ptr) - only its
    // context was released, and GetUUID() reads object state, which stays
    // valid - so this comparison is safe.
    EmulatorTile* deadTile = nullptr;
    for (EmulatorTile* tile : _tileGrid->tiles())
    {
        if (tile && tile->emulator() && tile->emulator()->GetUUID().toString() == emulatorId)
        {
            deadTile = tile;
            break;
        }
    }

    if (!deadTile)
    {
        // Not our tile (e.g. a headless instance created via WebAPI)
        publishStatus();
        return;
    }

    // Mirror the manual removal flow (removeLastTile): unbind audio if the
    // dead tile owned it, then dispose of the tile. RemoveEmulator is NOT
    // called - the instance was already destroyed by the external source.
    if (deadTile == _audioBoundTile)
    {
        unbindAudioFromTile();
    }

    deadTile->prepareForDeletion();
    _tileGrid->removeTile(deadTile, true);

    // Rebind audio to a remaining tile (matches manual removal behavior)
    if (!_audioBoundTile && !_tileGrid->tiles().empty())
    {
        bindAudioToTile(_tileGrid->tiles().front());
        qDebug() << "VideoWallWindow: rebound audio to first remaining tile after external destroy";
    }

    publishStatus();
}

void VideoWallWindow::setSingleEmulatorSyncMode(bool enable)
{
    if (!_tileGrid || _tileGrid->tiles().empty()) return;
    
    _singleSyncMode = enable;

    if (enable)
    {
        // ALWAYS use tile (0, 0) as the single primary tile & emulator instance
        EmulatorTile* primaryTile = _tileGrid->tiles().front();
        if (!primaryTile || !primaryTile->emulator())
        {
            qWarning() << "VideoWallWindow: Cannot enable single sync mode, no valid emulator at tile (0,0)";
            _singleSyncMode = false;
            return;
        }

        auto primaryEmulator = primaryTile->emulator();
        std::string primaryId = primaryEmulator->GetUUID().toString();

        // Dispose all OTHER emulators in EmulatorManager (free CPU & memory)
        EmulatorManager* manager = EmulatorManager::GetInstance();
        if (manager)
        {
            auto allIds = manager->GetEmulatorIds();
            for (const auto& id : allIds)
            {
                if (id != primaryId)
                {
                    manager->StopEmulator(id);
                    manager->RemoveEmulator(id);
                }
            }
        }

        // Point ALL 48 tiles in the grid to the single primary emulator instance
        for (EmulatorTile* tile : _tileGrid->tiles())
        {
            if (tile)
            {
                tile->setEmulator(primaryEmulator);
                tile->setPrimarySyncTile(false);
                tile->setSynchronousMode(true);
            }
        }

        // Configure tile (0, 0) as the primary sync tile
        primaryTile->setPrimarySyncTile(true);
        primaryTile->setSynchronousMode(true);

        // Ensure primary emulator is running
        primaryEmulator->Resume(execution::Requester{execution::Origin::Gui, {}});

        // Configure recording & bind HQ audio to tile (0, 0)
#ifdef ENABLE_RECORDING
        VideowallRecorder::instance().setSynchronousMode(true);
#endif
        bindAudioToTile(primaryTile);

        // Configure TileGrid single sync state with primary emulator ID
        _tileGrid->setSingleSyncMode(true);
        _tileGrid->setSyncEmulatorId(primaryId);
    }
    else
    {
        for (EmulatorTile* tile : _tileGrid->tiles())
        {
            if (tile)
            {
                tile->setSynchronousMode(false);
            }
        }
        _tileGrid->setSingleSyncMode(false);
#ifdef ENABLE_RECORDING
        VideowallRecorder::instance().setSynchronousMode(false);
#endif
    }
}

void VideoWallWindow::handleGpuAccelerationToggled(bool enabled)
{
    if (enabled == _useGPU)
        return;

    if (enabled && !TileGridWrapper::isGPUAvailable())
    {
        if (_gpuAccelerationAction)
            _gpuAccelerationAction->setChecked(false);
        return;
    }

    // Save current state
    std::vector<std::string> emulatorIds;
    int audioBoundIndex = -1;
    bool singleSyncMode = _singleSyncMode;
    std::string syncEmulatorId;

    if (_useGPU && _tileGridWrapper)
    {
        emulatorIds = _tileGridWrapper->emulatorIds();
        audioBoundIndex = _audioBoundIndex;
    }
    else if (_tileGrid)
    {
        for (EmulatorTile* tile : _tileGrid->tiles())
        {
            if (tile && tile->emulator())
                emulatorIds.push_back(tile->emulator()->GetUUID().toString());
        }
        // Find audio bound index
        if (_audioBoundTile)
        {
            int idx = 0;
            for (EmulatorTile* tile : _tileGrid->tiles())
            {
                if (tile == _audioBoundTile)
                {
                    audioBoundIndex = idx;
                    break;
                }
                ++idx;
            }
        }
    }

    // Detach emulators from old grid (keep them running)
    if (_useGPU && _tileGridWrapper)
    {
        _tileGridWrapper->detachAllEmulators();
        delete _tileGridWrapper;
        _tileGridWrapper = nullptr;
    }
    else if (_tileGrid)
    {
        _tileGrid->detachAllTiles();
        delete _tileGrid;
        _tileGrid = nullptr;
    }

    _useGPU = enabled;

    // Create new grid
    if (_useGPU)
    {
        _tileGridWrapper = new TileGridWrapper(this, true);
        setCentralWidget(_tileGridWrapper->widget());

        // Connect signals
        connect(_tileGridWrapper, &TileGridWrapper::tileClicked, this, &VideoWallWindow::onGpuTileClicked);

        connect(_tileGridWrapper, &TileGridWrapper::fileDropped, this, [this](int index, const QString& filePath) {
            auto emulator = _tileGridWrapper->emulatorAt(index);
            if (!emulator)
                return;

            QString ext = filePath.right(4).toLower();
            bool success = false;

            if (ext == ".sna" || ext == ".z80")
                success = emulator->LoadSnapshot(filePath.toStdString());
            else if (ext == ".scl" || ext == ".trd")
                success = emulator->LoadDisk(filePath.toStdString());
            else if (Emulator::IsTapeExtension(QFileInfo(filePath).suffix().toStdString()))
                success = emulator->LoadTape(filePath.toStdString());

            qDebug() << (success ? "Loaded" : "Failed to load") << filePath << "on tile" << index;
        });

        // Re-add emulators
        for (const auto& id : emulatorIds)
        {
            auto emulator = _emulatorManager->GetEmulator(id);
            if (emulator)
                _tileGridWrapper->addEmulator(emulator);
        }

        // Restore audio binding
        if (audioBoundIndex >= 0 && audioBoundIndex < _tileGridWrapper->emulatorCount())
        {
            auto emulator = _tileGridWrapper->emulatorAt(audioBoundIndex);
            if (emulator && _soundManager)
            {
                if (auto* fm = emulator->GetFeatureManager())
                {
                    fm->setFeature(Features::kSoundGeneration, true);
                    fm->setFeature(Features::kSoundHQ, true);
                }
                emulator->SetAudioCallback(_soundManager, &AppSoundManager::audioCallback,
                                           _soundManager->occupancyCell(), _soundManager->deviceDescriptor());
                emulator->SetAudioDeviceSampleRate(_soundManager->deviceSampleRate());
                _soundManager->setActiveContext(emulator->GetContext());
                _audioBoundIndex = audioBoundIndex;
            }
        }

        qInfo() << "Switched to GPU rendering";
    }
    else
    {
        _tileGrid = new TileGrid(this);
        setCentralWidget(_tileGrid);

        _tileGrid->setAutoFillBackground(true);
        QPalette pal = _tileGrid->palette();
        pal.setColor(QPalette::Window, Qt::black);
        _tileGrid->setPalette(pal);

        _tileGrid->installEventFilter(this);

        // Re-add emulators
        for (const auto& id : emulatorIds)
        {
            auto emulator = _emulatorManager->GetEmulator(id);
            if (emulator)
            {
                EmulatorTile* tile = new EmulatorTile(emulator, _tileGrid);
                connect(tile, &EmulatorTile::tileClicked, this, &VideoWallWindow::onTileClicked);
                _tileGrid->addTile(tile);
            }
        }

        // Restore audio binding
        if (audioBoundIndex >= 0)
        {
            const auto& tiles = _tileGrid->tiles();
            if (audioBoundIndex < static_cast<int>(tiles.size()))
            {
                bindAudioToTile(tiles[audioBoundIndex]);
            }
        }

        qInfo() << "Switched to software rendering";
    }

#ifdef ENABLE_RECORDING
    // The recorder grabs the grid it was pointed at: the old one is gone
    if (_useGPU && _tileGridWrapper)
        VideowallRecorder::instance().setTargetWidget(_tileGridWrapper->widget(), _tileGridWrapper->gpuGrid());
    else
        VideowallRecorder::instance().setTargetWidget(_tileGrid);
#endif

    // The menus are created after the event loop starts (initializeAfterEventLoopStart): a switch asked for before
    // that (--gpu on the command line) finds no action yet, and createMenus checks it from _useGPU
    if (_gpuAccelerationAction)
        _gpuAccelerationAction->setChecked(_useGPU);
    // A new grid starts with smooth motion off: the wall's setting again
    applySmoothMotion();
}

void VideoWallWindow::setSmoothMotion(smoothmotion::Mode mode)
{
    _smoothMode = mode;
    applySmoothMotion();
    // What the tiles do with it, on the GUI plane's state once a second while it is on (off: no timer)
    if (mode != smoothmotion::Mode::Off && !_smoothStateTimer)
    {
        _smoothStateTimer = new QTimer(this);
        _smoothStateTimer->setInterval(1000);
        connect(_smoothStateTimer, &QTimer::timeout, this, [this] { publishGuiState(); });
        _smoothStateTimer->start();
    }
    else if (mode == smoothmotion::Mode::Off && _smoothStateTimer)
    {
        delete _smoothStateTimer;
        _smoothStateTimer = nullptr;
    }
    publishGuiState();
}

void VideoWallWindow::applySmoothMotion()
{
    if (_smoothMenu)
    {
        _smoothMenu->setEnabled(_useGPU);
        for (QAction* action : _smoothMenu->actions())
            action->setChecked(action->objectName() ==
                               QStringLiteral("smoothMotion_") + smoothmotion::ModeName(_smoothMode));
    }
    // The software grid draws every frame as it is
    if (TileGridGL* grid = (_useGPU && _tileGridWrapper) ? _tileGridWrapper->gpuGrid() : nullptr)
        grid->setSmoothMotion(_smoothMode);
}

int VideoWallWindow::tileCount() const
{
    if (_useGPU && _tileGridWrapper)
        return _tileGridWrapper->emulatorCount();
    else if (_tileGrid)
        return static_cast<int>(_tileGrid->tiles().size());
    return 0;
}

std::vector<std::string> VideoWallWindow::allEmulatorIds() const
{
    if (_useGPU && _tileGridWrapper)
        return _tileGridWrapper->emulatorIds();

    std::vector<std::string> ids;
    if (_tileGrid)
    {
        for (const auto* tile : _tileGrid->tiles())
        {
            if (tile && tile->emulator())
                ids.push_back(tile->emulator()->GetUUID().toString());
        }
    }
    return ids;
}

int VideoWallWindow::focusedTile() const
{
    if (_useGPU && _tileGridWrapper)
        return _audioBoundIndex < _tileGridWrapper->emulatorCount() ? _audioBoundIndex : -1;
    if (_tileGrid && _audioBoundTile)
    {
        const std::vector<EmulatorTile*>& tiles = _tileGrid->tiles();
        const auto at = std::find(tiles.begin(), tiles.end(), _audioBoundTile.data());
        if (at != tiles.end())
            return static_cast<int>(at - tiles.begin());
    }
    return -1;
}

std::shared_ptr<Emulator> VideoWallWindow::emulatorAt(int index) const
{
    if (_useGPU && _tileGridWrapper)
        return _tileGridWrapper->emulatorAt(index);

    if (_tileGrid)
    {
        const auto& tiles = _tileGrid->tiles();
        if (index >= 0 && index < static_cast<int>(tiles.size()))
            return tiles[index]->emulator();
    }
    return nullptr;
}

void VideoWallWindow::setGridFullscreenMode(bool fullscreen)
{
    if (_useGPU && _tileGridWrapper)
    {
        _tileGridWrapper->setFullscreenMode(fullscreen);
    }
    else if (_tileGrid)
    {
        _tileGrid->setFullscreenMode(fullscreen);
        if (fullscreen)
        {
            _tileGrid->setMinimumSize(0, 0);
            _tileGrid->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        }
    }
}

void VideoWallWindow::clearGrid()
{
    if (_useGPU && _tileGridWrapper)
        _tileGridWrapper->clearAllEmulators();
    else if (_tileGrid)
        _tileGrid->clearAllTiles();
    publishStatus();
}

void VideoWallWindow::startGuiControl()
{
    guicontrol::HostOptions options;
    options.program = QStringLiteral("unreal-videowall");
    options.version = QCoreApplication::applicationVersion();
    options.FromEnvironment();
    // The WebAPI this process serves: where a client crosses from a tile to its machine (design §4.6)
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
    new guicontrol::WindowBinding(*_guiHost, this, QStringLiteral("main"));
    guicontrol::Node& view = _guiHost->Root().AddChild(QStringLiteral("main")).AddChild(QStringLiteral("tilegrid"));
    view.AddInterface(QStringLiteral("tilegrid"));
    view.SetCommand(QStringLiteral("tilegrid.single_sync"), [this](const guicontrol::Call& call) {
        bool on = false;
        guicontrol::Result failure;
        if (!guicontrol::params::Toggle(call.params, _singleSyncMode, on, failure))
            return failure;
        if (on && (!_tileGrid || _tileGrid->tiles().empty() || !_tileGrid->tiles().front()->emulator()))
            return guicontrol::Result::Failure(guicontrol::errors::kNotNow,
                                               QStringLiteral("single sync needs a machine on the first tile"));
        setSingleEmulatorSyncMode(on);
        if (_singleSyncMode != on)
            return guicontrol::Result::Failure(guicontrol::errors::kFailed,
                                               QStringLiteral("single sync did not switch %1").arg(on ? "on" : "off"));
        publishStatus();
        return guicontrol::Result::Success(QJsonObject{{"single_sync", on}});
    });
    view.SetCommand(QStringLiteral("tilegrid.smooth_motion"), [this](const guicontrol::Call& call) {
        const QString word = call.params.value(QStringLiteral("mode")).toString();
        smoothmotion::Mode mode = smoothmotion::Mode::Off;
        if (word.isEmpty() || !smoothmotion::ParseMode(word.toUtf8().constData(), mode) ||
            mode == smoothmotion::Mode::Auto)
            return guicontrol::Result::Failure(
                guicontrol::errors::kBadRequest,
                QStringLiteral("mode takes off, blend, interpolate-lite or interpolate, not '%1'").arg(word));
        if (mode != smoothmotion::Mode::Off && !_useGPU)
            return guicontrol::Result::Failure(guicontrol::errors::kNotNow,
                                               QStringLiteral("smooth motion needs GPU rendering (View > GPU "
                                                              "Acceleration)"));
        setSmoothMotion(mode);
        publishStatus();
        return guicontrol::Result::Success(
            QJsonObject{{"smooth_motion", QLatin1String(smoothmotion::ModeName(_smoothMode))}});
    });
    view.SetCommand(QStringLiteral("tilegrid.focus"), [this](const guicontrol::Call& call) {
        const int tile = call.params.value(QStringLiteral("tile")).toInt(-1);
        if (tile < 0 || tile >= tileCount())
            return guicontrol::Result::Failure(guicontrol::errors::kBadRequest,
                                               QStringLiteral("no tile %1: the wall has %2").arg(tile).arg(tileCount()));
        if (_singleSyncMode)
            return guicontrol::Result::Failure(guicontrol::errors::kNotNow,
                                               QStringLiteral("single sync: the tiles show one machine"));
        if (focusedTile() != tile)
        {
            if (_useGPU && _tileGridWrapper)
                onGpuTileClicked(tile);
            else if (_tileGrid)
                onTileClicked(_tileGrid->tiles()[static_cast<size_t>(tile)]);
        }
        if (focusedTile() != tile)
            return guicontrol::Result::Failure(guicontrol::errors::kFailed,
                                               QStringLiteral("tile %1 did not take the focus").arg(tile));
        return guicontrol::Result::Success(QJsonObject{{"focused", tile}});
    });
    view.SetCommand(QStringLiteral("tilegrid.layout"), [this](const guicontrol::Call& call) {
        const QString preset = call.params.value(QStringLiteral("preset")).toString();
        WindowMode want = WindowMode::Windowed;
        if (preset == QLatin1String("frameless"))
            want = WindowMode::Frameless;
        else if (preset == QLatin1String("fullscreen"))
            want = WindowMode::Fullscreen;
        else if (preset != QLatin1String("windowed"))
            return guicontrol::Result::Failure(
                guicontrol::errors::kBadRequest,
                QStringLiteral("preset %1: windowed, frameless or fullscreen").arg(preset));
        if (_windowMode != want)
        {
            // Back to the window first, then into the other mode: each toggle restores what it saved
            if (_windowMode == WindowMode::Frameless)
                toggleFramelessMode();
            else if (_windowMode == WindowMode::Fullscreen)
                toggleFullscreenMode();
            if (want == WindowMode::Frameless)
                toggleFramelessMode();
            else if (want == WindowMode::Fullscreen)
                toggleFullscreenMode();
        }
        if (_windowMode != want)
            return guicontrol::Result::Failure(guicontrol::errors::kFailed,
                                               QStringLiteral("the wall did not switch to %1").arg(preset));
        publishGuiState();
        return guicontrol::Result::Success(QJsonObject{{"layout", preset}});
    });
    publishGuiState();
}

void VideoWallWindow::publishGuiState() const
{
    if (!_guiHost)
        return;
    guicontrol::Node* view = _guiHost->Root().Find(QStringLiteral("main/tilegrid"));
    if (view == nullptr)
        return;
    QJsonArray tiles;
    for (const std::string& id : allEmulatorIds())
        tiles.append(QJsonObject{{"instance", QString::fromStdString(id)}});
    const int focused = focusedTile();
    const char* layout = _windowMode == WindowMode::Frameless    ? "frameless"
                         : _windowMode == WindowMode::Fullscreen ? "fullscreen"
                                                                 : "windowed";
    // Smooth motion: the mode asked for, and what the tiles did with it (absent on the software grid and while off)
    QJsonValue smooth;
    if (const TileGridGL* grid = (_useGPU && _tileGridWrapper) ? _tileGridWrapper->gpuGrid() : nullptr;
        grid && grid->smoothMotion() != smoothmotion::Mode::Off)
    {
        const TileGridGL::SmoothStats stats = grid->smoothStats();
        smooth = QJsonObject{{"tiles", stats.tiles},
                             {"moving", stats.moving},
                             {"stepped_down", stats.steppedDown},
                             {"too_slow", stats.tooSlow},
                             {"frames_only", stats.framesOnly},
                             {"wall_steps", stats.wallSteps},
                             {"pictures", static_cast<qint64>(stats.pictures)},
                             {"between", static_cast<qint64>(stats.between)},
                             {"step_ms", stats.lastStepMs},
                             {"max_step_ms", stats.maxStepMs},
                             {"threads", stats.threads}};
    }
    view->SetState(QJsonObject{{"tiles", tiles},
                               {"focused", focused >= 0 ? QJsonValue(focused) : QJsonValue()},
                               {"single_sync", _singleSyncMode},
                               {"layout", QLatin1String(layout)},
                               {"smooth_motion", QLatin1String(smoothmotion::ModeName(_smoothMode))},
                               {"smooth", smooth}});
}

void VideoWallWindow::publishStatus() const
{
    publishGuiState();
    if (!_statusShm.data)
    {
        ipc::ShmCreate(_statusShm, "unreal_videowall_status", 1024);
        if (!_statusShm.data)
            return;
    }

    int count = tileCount();
    auto layout = TileLayoutManager::calculateLayout(count);

    uint32_t flags = 0;
    if (_useGPU) flags |= 1;
    if (_isFullscreen) flags |= 2;
    if (_singleSyncMode) flags |= 4;

    QJsonObject jsonRoot;
    QJsonArray emuIdsArray;
    for (const auto& id : allEmulatorIds())
    {
        emuIdsArray.append(QString::fromStdString(id));
    }
    jsonRoot["emulator_ids"] = emuIdsArray;

    QByteArray jsonBytes = QJsonDocument(jsonRoot).toJson(QJsonDocument::Compact);
    uint32_t jsonLen = std::min(static_cast<uint32_t>(jsonBytes.size()), static_cast<uint32_t>(1024 - 40));

    uint8_t* dest = static_cast<uint8_t*>(_statusShm.data);
    std::memset(dest, 0, 1024);

    // Magic "VWST"
    dest[0] = 'V'; dest[1] = 'W'; dest[2] = 'S'; dest[3] = 'T';

    uint32_t version = 1;
    uint32_t pid = static_cast<uint32_t>(QCoreApplication::applicationPid());
    double ts = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    uint32_t uTileCount = static_cast<uint32_t>(count);
    uint32_t uCols = static_cast<uint32_t>(layout.cols);
    uint32_t uRows = static_cast<uint32_t>(layout.rows);

    std::memcpy(dest + 4, &version, sizeof(version));
    std::memcpy(dest + 8, &pid, sizeof(pid));
    std::memcpy(dest + 12, &ts, sizeof(ts));
    std::memcpy(dest + 20, &uTileCount, sizeof(uTileCount));
    std::memcpy(dest + 24, &uCols, sizeof(uCols));
    std::memcpy(dest + 28, &uRows, sizeof(uRows));
    std::memcpy(dest + 32, &flags, sizeof(flags));
    std::memcpy(dest + 36, &jsonLen, sizeof(jsonLen));

    if (jsonLen > 0)
    {
        std::memcpy(dest + 40, jsonBytes.constData(), jsonLen);
    }
}

#include "moc_VideoWallWindow.cpp"
