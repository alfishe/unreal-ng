#include "devicescreenwrapper.h"
#include "devicescreen.h"
#include "devicescreenglwindow.h"
#include "hud/qt/hudoverlay.h"

#include <QDebug>
#include <QGuiApplication>
#include <QTimer>
#include <memory>
#include <QKeyEvent>
#include <QPixmap>
#include <cstring>
#include <QWidget>
#include <QWindow>

#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/mouse/mousemanager.h"
#include "emulator/mousecapturecontroller.h"

#ifdef Q_OS_MACOS
/// macOS shows the native menu bar of the focus window, and Qt installs it only when a window that has one takes the
/// focus. An embedded window (QWidget::createWindowContainer) has none: when it is the first to take the focus (a
/// launch that leaves the app inactive, then a click into the picture) the menu bar stays Qt's empty default until the
/// top-level window is focused. Hand the focus to the top-level once and back. The same helper is in
/// `unreal-videowall/src/videowall/TileGridWrapper.cpp`.
static void ShowMenuBarOnFirstFocus(QWidget* container, QWindow* embedded)
{
    auto shown = std::make_shared<bool>(false);
    auto onFocus = [container, embedded, shown](QWindow* focus) {
        QWindow* top = container->window()->windowHandle();
        if (*shown || !focus || !top)
            return;
        if (focus == top)
        {
            *shown = true;
            return;
        }
        if (focus != embedded)
            return;
        *shown = true;
        top->requestActivate();
        QTimer::singleShot(0, embedded, [embedded]() { embedded->requestActivate(); });
    };
    QObject::connect(qGuiApp, &QGuiApplication::focusWindowChanged, container, onFocus);
}
#endif

DeviceScreenWrapper::DeviceScreenWrapper(QWidget* parent)
    : DeviceScreenWrapper(parent, DeviceScreenGLWindow::probeGPUAcceleration())
{
}

DeviceScreenWrapper::DeviceScreenWrapper(QWidget* parent, bool useGPU)
    : QObject(parent)
{
    // Try GPU-accelerated rendering with QOpenGLWindow for tear-free vsync
    if (useGPU && DeviceScreenGLWindow::probeGPUAcceleration())
    {
        try
        {
            _gpuWindow = new DeviceScreenGLWindow();
            _widget = QWidget::createWindowContainer(_gpuWindow, parent);
            // No minimum of its own: the window's content frame holds 1x, which on a scaled desktop is fewer logical
            // pixels than 352x288 (MainWindow::updateScreenMinimumSize)
            _widget->setFocusPolicy(Qt::StrongFocus);
            _widget->installEventFilter(this);
#ifdef Q_OS_MACOS
            ShowMenuBarOnFirstFocus(_widget, _gpuWindow);
#endif
            _useGPU = true;

            // Forward drag/drop signals from GPU window
            connect(_gpuWindow, &DeviceScreenGLWindow::filesDropped, this, &DeviceScreenWrapper::filesDropped);
            connect(_gpuWindow, &DeviceScreenGLWindow::dragEntered, this, &DeviceScreenWrapper::dragEntered);
            connect(_gpuWindow, &DeviceScreenGLWindow::dragLeft, this, &DeviceScreenWrapper::dragLeft);
            connect(_gpuWindow, &DeviceScreenGLWindow::recordingPictureReady, this,
                    &DeviceScreenWrapper::recordingPictureReady);

            qInfo() << "DeviceScreenWrapper: Using GPU-accelerated rendering (QOpenGLWindow)";
        }
        catch (...)
        {
            qWarning() << "DeviceScreenWrapper: GPU window creation failed";
            delete _gpuWindow;
            _gpuWindow = nullptr;
        }
    }

    // Fall back to software rendering
    if (!_useGPU)
    {
        _software = new DeviceScreen(parent);
        _widget = _software;
        connect(_software, &DeviceScreen::recordingPictureReady, this, &DeviceScreenWrapper::recordingPictureReady);
        qInfo() << "DeviceScreenWrapper: Using software rendering";
    }

    setupMouseCapture();
}

void DeviceScreenWrapper::setupMouseCapture()
{
    _mouseCapture = new MouseCaptureController(this);

    MouseCaptureController::Surface surface;
    if (_useGPU && _gpuWindow)
    {
        DeviceScreenGLWindow* window = _gpuWindow;
        surface.centerGlobal = [window] { return window->mapToGlobal(QPoint(window->width() / 2, window->height() / 2)); };
        surface.logicalSize = [window] { return window->drawnPictureSize(); };
        surface.devicePixelRatio = [window] { return window->devicePixelRatio(); };
        surface.setCursorHidden = [window](bool hidden) {
            if (hidden)
                window->setCursor(Qt::BlankCursor);
            else
                window->unsetCursor();
        };
        surface.takeFocus = [window, this] {
            if (_widget)
                _widget->setFocus(Qt::MouseFocusReason);
            window->requestActivate();
        };
        _mouseCapture->setSourceSizeProvider([window] { return window->displaySourceRect().size(); });
        window->setMouseCapture(_mouseCapture);
    }
    else if (_software)
    {
        DeviceScreen* screen = _software;
        surface.centerGlobal = [screen] { return screen->mapToGlobal(screen->rect().center()); };
        surface.logicalSize = [screen] { return screen->size(); };
        surface.devicePixelRatio = [screen] { return screen->devicePixelRatioF(); };
        surface.setCursorHidden = [screen](bool hidden) {
            if (hidden)
                screen->setCursor(Qt::BlankCursor);
            else
                screen->unsetCursor();
        };
        surface.takeFocus = [screen] { screen->setFocus(Qt::MouseFocusReason); };
        surface.setMouseTracking = [screen](bool on) { screen->setMouseTracking(on); };
        _mouseCapture->setSourceSizeProvider([screen] { return screen->displaySourceRect().size(); });
        screen->setMouseCapture(_mouseCapture);
    }
    // gamescope composes the Steam Deck's touchscreen as an absolute pointer (motion and a press, no touch events):
    // captured, the pointer is a relative pad, not a mouse to warp
    surface.pointerIsTouch = qEnvironmentVariable("XDG_CURRENT_DESKTOP") == QLatin1String("gamescope");
    _mouseCapture->setSurface(std::move(surface));

    _mouseCapture->setHostSettingsProvider([this] {
        MouseCaptureController::HostSettings settings;
        std::shared_ptr<Emulator> emulator = _emulator.lock();
        EmulatorContext* context = emulator ? emulator->GetContext() : nullptr;
        if (context)
        {
            // Capture only while a program reads the mouse (Kempston port polled within the last second;
            // not in TR-DOS, not under the 128K ROM). Devices that cannot tell count as in use when fitted
            settings.mouseFitted = context->pMouseManager && context->pMouseManager->IsMouseInUse();
            settings.swapButtons = context->config.input.mouseswap != 0;
            // CONFIG::input.mousescale is a plain char - unsigned on ARM, so cast before use
            settings.scaleLog2 = static_cast<signed char>(context->config.input.mousescale);
            settings.releaseKey = context->config.input.mouseReleaseKey;
        }
        return settings;
    });
}

bool DeviceScreenWrapper::eventFilter(QObject* watched, QEvent* event)
{
    // The container is a QWidget: its QWidget::event would turn Tab into focus traversal before any key
    // handler sees it. Every other key keeps its path (the container ignores it, the content frame forwards it)
    if (watched == _widget && _gpuWindow && (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease))
    {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Tab || keyEvent->key() == Qt::Key_Backtab)
        {
            if (event->type() == QEvent::KeyPress)
                _gpuWindow->handleExternalKeyPress(keyEvent);
            else
                _gpuWindow->handleExternalKeyRelease(keyEvent);
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

DeviceScreenWrapper::~DeviceScreenWrapper()
{
    // The screen widget is parented to the content frame, so Qt would only destroy it
    // together with the frame. When the wrapper is replaced at runtime (GPU <-> software
    // switch) the orphaned widget would otherwise stay alive and visible at its old
    // geometry, leaving a stale copy of the screen behind after every resize.
    // The capture first: its surface callbacks point into the widget
    if (_mouseCapture)
    {
        _mouseCapture->release();
        _mouseCapture->setSurface({});
    }
    delete _widget;
    _widget = nullptr;
    _gpuWindow = nullptr;  // Owned by the container widget
    _software = nullptr;
}

void DeviceScreenWrapper::init(uint16_t width, uint16_t height, void* buffer, float aspect)
{
    _pictureAspect = aspect > 0.0f ? aspect : 0.0f;
    if (_useGPU && _gpuWindow)
        _gpuWindow->init(width, height, buffer, _pictureAspect);
    else if (_software)
        _software->init(width, height, buffer, _pictureAspect);

    emit screenInitialized();
    emit pictureGeometryChanged();
}

void DeviceScreenWrapper::init(const FramebufferDescriptor& framebuffer, const Screen& screen)
{
    init(framebuffer.width, framebuffer.height, framebuffer.memoryBuffer, PictureAspect(framebuffer, screen));
}

float DeviceScreenWrapper::PictureAspect(const FramebufferDescriptor& framebuffer, const Screen& screen)
{
    // The machine's raster is a CRT picture (DisplayGeometry); a video card's picture (VGA modes) is not
    if (!screen.IsExternalPictureActive() || framebuffer.height == 0)
        return 0.0f;
    return static_cast<float>(framebuffer.width) / static_cast<float>(framebuffer.height);
}

void DeviceScreenWrapper::detach()
{
    _emulator.reset();
    if (_mouseCapture)
        _mouseCapture->setTargetEmulatorId("");

    if (_useGPU && _gpuWindow)
        _gpuWindow->detach();
    else if (_software)
        _software->detach();
}

void DeviceScreenWrapper::refresh()
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->refresh();
    else if (_software)
        _software->refresh();
    emit refreshed();
}

QRect DeviceScreenWrapper::pictureGlobalRect() const
{
    if (_useGPU && _gpuWindow)
    {
        const QSize size = _gpuWindow->drawnPictureSize();
        const QPoint center = _gpuWindow->mapToGlobal(QPoint(_gpuWindow->width() / 2, _gpuWindow->height() / 2));
        return QRect(center.x() - size.width() / 2, center.y() - size.height() / 2, size.width(), size.height());
    }
    if (_software)
        return QRect(_software->mapToGlobal(QPoint(0, 0)), _software->size());
    return {};
}

QRectF DeviceScreenWrapper::pictureSourceRect() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->displaySourceRect();
    if (_software)
        return _software->displaySourceRect();
    return {};
}

namespace
{
/// The software screen as drawn, with or without its child widgets: the HUD is one (QWidget::grab takes children
/// too, so a recording or a "no HUD" grab showed it)
QPixmap GrabSoftwareScreen(QWidget* screen, bool children)
{
    if (children)
        return screen->grab();
    const qreal ratio = screen->devicePixelRatioF();
    QPixmap pixmap((QSizeF(screen->size()) * ratio).toSize());
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::black);
    screen->render(&pixmap, QPoint(), QRegion(), QWidget::DrawWindowBackground);
    return pixmap;
}
}  // namespace

bool DeviceScreenWrapper::grabWindowPicture(QImage& image, std::string& error, int pictureHeight)
{
    if (_useGPU && _gpuWindow)
    {
        image = _gpuWindow->renderWindowImage(false, pictureHeight);
        if (!image.isNull() && pictureHeight <= 0)  // a picture drawn at its own height is the whole image
            image = image.copy(_gpuWindow->pictureDeviceRect().intersected(image.rect()));
    }
    else if (_software && pictureHeight > 0)
    {
        image = _software->renderPicture(pictureHeight);  // the CRT drawn at the height asked, as the GPU does
    }
    else if (_software)
    {
        const QPixmap pixmap = GrabSoftwareScreen(_software, false);
        image = pixmap.toImage();
        // The picture's own device pixels: the widget may be a pixel or two larger (fractional scaling)
        image = image.copy(QRect(QPoint(0, 0), _software->pictureDevicePixels()).intersected(image.rect()));
    }
    if (image.isNull())
    {
        error = "The screen has drawn no picture yet";
        return false;
    }
    return true;
}

bool DeviceScreenWrapper::setRecordingCapture(bool enabled, int pictureHeight)
{
    if (_useGPU && _gpuWindow)
    {
        _gpuWindow->setRecordingCapture(enabled, pictureHeight);
        return true;
    }
    // The software screen keeps the frames its paints draw at the window's size; a picture of its own height is
    // drawn on request (renderPicture)
    if (_software && (pictureHeight <= 0 || !enabled))
    {
        _software->setRecordingCapture(enabled);
        return enabled;
    }
    return false;
}

void DeviceScreenWrapper::setRecordingFrame(const RecordingFrameLayout& layout)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setRecordingFrame(layout);
}

void DeviceScreenWrapper::takeRecordingPictures(std::vector<RecordingPicture>& out)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->takeRecordingPictures(out);
    else if (_software)
        _software->takeRecordingPictures(out);
}

bool DeviceScreenWrapper::grabRecordingPicture(RecordingPicture& picture, std::string& error, int pictureHeight)
{
    picture = {};
    if (_useGPU && _gpuWindow && _gpuWindow->recordingCaptureOn() && _gpuWindow->grabRecordingPicture(picture))
        return true;
    picture = {};
    if (!grabWindowPicture(picture.image, error, pictureHeight))
        return false;
    if (!_useGPU && _software)
        picture.number = _software->preparedFrameNumber();
    return true;
}

bool DeviceScreenWrapper::grabWindowView(WindowViewGrab& out, std::string& error, bool hud, int pictureHeight)
{
    QImage image;
    QRect viewport;
    QRect picture;
    double ratio = 1.0;
    if (_useGPU && _gpuWindow)
    {
        // The GL window fills the screen area; paintGL draws the picture centered in it at drawnPictureSize. Rendered
        // afresh: the back buffer QOpenGLWindow::grabFramebuffer reads holds the frame before the last swap, so a
        // paused machine would show a setting changed after its last frame only on the next one
        image = _gpuWindow->renderWindowImage(hud, pictureHeight);
        ratio = _gpuWindow->devicePixelRatio();
        viewport = QRect(0, 0, _gpuWindow->width(), _gpuWindow->height());
        const QSize drawn = _gpuWindow->drawnPictureSize();
        picture = QRect((viewport.width() - drawn.width()) / 2, (viewport.height() - drawn.height()) / 2, drawn.width(),
                        drawn.height());
        out.backend = "gpu";
    }
    else if (_software && pictureHeight > 0)
    {
        // The CRT drawn at the height asked, as the GPU does; the HUD is the window's, at its size: left out
        image = _software->renderPicture(pictureHeight);
        picture = viewport = image.rect();
        out.backend = "software";
    }
    else if (_software)
    {
        // The widget keeps the picture's shape inside its parent (fitToParent): the widget is the picture
        const QPixmap pixmap = GrabSoftwareScreen(_software, hud);
        image = pixmap.toImage();
        ratio = pixmap.devicePixelRatio();
        const QWidget* parent = _software->parentWidget();
        viewport = parent ? QRect(QPoint(0, 0), parent->size()) : QRect(QPoint(0, 0), _software->size());
        picture = parent ? _software->geometry() : viewport;
        image = image.copy(QRect(QPoint(0, 0), _software->pictureDevicePixels()).intersected(image.rect()));
        out.backend = "software";
    }
    if (image.isNull() || picture.isEmpty())
    {
        error = "The screen has drawn no picture yet";
        return false;
    }

    if (out.backend == "gpu" && pictureHeight <= 0)  // a picture drawn at its own height is the whole image
        image = image.copy(_gpuWindow->pictureDeviceRect().intersected(image.rect()));
    image = image.convertToFormat(QImage::Format_RGBA8888);

    out.width = static_cast<uint16_t>(image.width());
    out.height = static_cast<uint16_t>(image.height());
    const size_t lineBytes = static_cast<size_t>(out.width) * 4;
    out.rgba.resize(lineBytes * out.height);
    for (int y = 0; y < image.height(); ++y)
        std::memcpy(out.rgba.data() + lineBytes * static_cast<size_t>(y), image.constScanLine(y), lineBytes);
    // The grab has no alpha of its own: what the window shows is opaque
    for (size_t i = 3; i < out.rgba.size(); i += 4)
        out.rgba[i] = 0xFF;

    auto rect = [](const QRect& r) {
        return PictureRect{static_cast<uint16_t>(r.x()), static_cast<uint16_t>(r.y()), static_cast<uint16_t>(r.width()),
                           static_cast<uint16_t>(r.height())};
    };
    out.viewport = rect(viewport);
    out.picture = rect(picture);
    out.devicePixelRatio = ratio;
    return true;
}

void DeviceScreenWrapper::setFrameSource(ScreenFrames source)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setFrameSource(std::move(source));
    else if (_software)
        _software->setFrameSource(std::move(source));
}

void DeviceScreenWrapper::setGameVideo(const smoothmotion::GameVideo* game)
{
    if (_gpuWindow)
        _gpuWindow->setGameVideo(game);
    if (_software)
        _software->setGameVideo(game);
}

void DeviceScreenWrapper::clearFrameSource()
{
    // Plain member forwards only (no Qt calls): safe from the MessageCenter
    // worker. The backends take their own mutex around the cut.
    if (_useGPU && _gpuWindow)
        _gpuWindow->clearFrameSource();
    else if (_software)
        _software->clearFrameSource();
}

void DeviceScreenWrapper::setEmulator(std::shared_ptr<Emulator> emulator)
{
    _emulator = emulator;
    if (_mouseCapture)
        _mouseCapture->setTargetEmulatorId(emulator ? emulator->GetId() : std::string());

    if (_useGPU && _gpuWindow)
        _gpuWindow->setEmulator(emulator);
    else if (_software)
        _software->setEmulator(emulator);
}

void DeviceScreenWrapper::setDisplayViewport(const DisplayViewport& viewport)
{
    _displayViewport = viewport;
    _hasViewport = true;

    if (_useGPU && _gpuWindow)
        _gpuWindow->setDisplayViewport(viewport);
    else if (_software)
        _software->setDisplayViewport(viewport);

    emit pictureGeometryChanged();
}

void DeviceScreenWrapper::setPictureView(PictureView::Mode mode)
{
    _pictureView = mode;
    if (_useGPU && _gpuWindow)
        _gpuWindow->setPictureView(mode);
    else if (_software)
        _software->setPictureView(mode);
    emit pictureGeometryChanged();
}

void DeviceScreenWrapper::holdPresents(bool hold)
{
    if (_gpuWindow)
        _gpuWindow->holdPresents(hold);
}

void DeviceScreenWrapper::setIntegerScale(bool on)
{
    _integerScale = on;
    if (_gpuWindow)
        _gpuWindow->setIntegerScale(on);
    if (_software)
        _software->setIntegerScale(on);
    emit pictureGeometryChanged();
}

void DeviceScreenWrapper::setHudOverlay(HudOverlay* overlay)
{
    _hudOverlay = overlay;
    if (_useGPU && _gpuWindow && _hudOverlay)
    {
        _gpuWindow->setHudOverlay(_hudOverlay);
        _hudOverlay->setTargetWindow(_gpuWindow);
    }
}

bool DeviceScreenWrapper::setOverlayPainter(std::function<void(QPainter&, int width, int height)> painter)
{
    if (!_useGPU || !_gpuWindow)
        return false;
    _gpuWindow->setOverlayPainter(std::move(painter));
    _gpuWindow->requestUpdate();
    return true;
}

void DeviceScreenWrapper::setOverlayPointer(std::function<bool(QEvent::Type, const QPointF&, int, int)> pointer)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setOverlayPointer(std::move(pointer));
}

void DeviceScreenWrapper::updateOverlay()
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->requestUpdate();
}

void DeviceScreenWrapper::clearDisplayViewport()
{
    _hasViewport = false;

    if (_useGPU && _gpuWindow)
        _gpuWindow->clearDisplayViewport();
    else if (_software)
        _software->clearDisplayViewport();

    emit pictureGeometryChanged();
}

void DeviceScreenWrapper::prepareForShutdown()
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->prepareForShutdown();
    else if (_software)
        _software->prepareForShutdown();
}

void DeviceScreenWrapper::handleExternalKeyPress(QKeyEvent* event)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->handleExternalKeyPress(event);
    else if (_software)
        _software->handleExternalKeyPress(event);
}

void DeviceScreenWrapper::handleExternalKeyRelease(QKeyEvent* event)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->handleExternalKeyRelease(event);
    else if (_software)
        _software->handleExternalKeyRelease(event);
}

QImage DeviceScreenWrapper::grabFramebuffer()
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->grabFramebuffer();
    else if (_software)
        return _software->grabFramebuffer();
    return QImage();
}

void DeviceScreenWrapper::fitToParent()
{
    if (_software)
    {
        _software->fitToParent();
    }
    else if (_widget)
    {
        if (QWidget* parent = _widget->parentWidget())
            _widget->resize(parent->size());
    }
}

QSize DeviceScreenWrapper::sizeHint() const
{
    if (_software)
        return _software->sizeHint();
    return QSize(352, 288);
}

void DeviceScreenWrapper::setCRTEffectsEnabled(bool enabled)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setCRTEffectsEnabled(enabled);
    else if (_software)
        _software->setCRTEffectsEnabled(enabled);
}

bool DeviceScreenWrapper::crtEffectsEnabled() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->crtEffectsEnabled();
    else if (_software)
        return _software->crtEffectsEnabled();
    return false;
}

void DeviceScreenWrapper::setCRTProfile(CRTProfile profile)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setCRTProfile(profile);
    else if (_software)
        _software->setCRTProfile(profile);
}

void DeviceScreenWrapper::setCRTProfile(const CRTProfileParams& params)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setCRTProfile(params);
    else if (_software)
        _software->setCRTProfile(params);
}

CRTProfile DeviceScreenWrapper::crtProfile() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->crtProfile();
    else if (_software)
        return _software->crtProfile();
    return CRTProfile::None;
}

CRTProfileParams DeviceScreenWrapper::crtParams() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->crtParams();
    else if (_software)
        return _software->crtParams();
    return CRTProfileParams::None();
}

void DeviceScreenWrapper::setCRTParams(const CRTProfileParams& params)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setCRTParams(params);
    else if (_software)
        _software->setCRTParams(params);
}

std::vector<SlangPresetRunner::Parameter> DeviceScreenWrapper::presetParameters() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->presetParameters();
    return {};
}

bool DeviceScreenWrapper::setPresetParameter(const QString& name, float value)
{
    return _useGPU && _gpuWindow && _gpuWindow->setPresetParameter(name, value);
}

void DeviceScreenWrapper::resetPresetParameters()
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->resetPresetParameters();
}

std::map<QString, float> DeviceScreenWrapper::presetOverrides() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->presetOverrides();
    return {};
}

void DeviceScreenWrapper::setPresetOverrides(const std::map<QString, float>& overrides)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setPresetOverrides(overrides);
}

bool DeviceScreenWrapper::loadCustomShader(const QString& name)
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->loadCustomShader(name);
    return false;
}

QString DeviceScreenWrapper::customShader() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->customShader();
    return QString();
}

std::vector<QString> DeviceScreenWrapper::availableShaders()
{
    return DeviceScreenGLWindow::availableShaders();
}

bool DeviceScreenWrapper::isGPUAvailable()
{
    return DeviceScreenGLWindow::probeGPUAcceleration();
}

std::string DeviceScreenWrapper::activeRenderer() const
{
    return _useGPU && _gpuWindow ? _gpuWindow->activeRenderer() : std::string();
}

bool DeviceScreenWrapper::recheckGPUAvailable()
{
    return DeviceScreenGLWindow::reprobeGPUAcceleration();
}

void DeviceScreenWrapper::setTemporalBlendingEnabled(bool enabled)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setTemporalBlendingEnabled(enabled);
    else if (_software)
        _software->setTemporalBlendingEnabled(enabled);
}

WindowPresentStats DeviceScreenWrapper::presentStats() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->presentStats();
    if (_software)
        return _software->presentStats();
    return {};
}

bool DeviceScreenWrapper::temporalBlendingEnabled() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->temporalBlendingEnabled();
    else if (_software)
        return _software->temporalBlendingEnabled();
    return false;
}

void DeviceScreenWrapper::setTemporalHistorySize(int frames)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setTemporalHistorySize(frames);
    else if (_software)
        _software->setTemporalHistorySize(frames);
}

int DeviceScreenWrapper::temporalHistorySize() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->temporalHistorySize();
    else if (_software)
        return _software->temporalHistorySize();
    return 2;
}

void DeviceScreenWrapper::setTemporalWeightMode(int mode)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setTemporalWeightMode(mode);
    else if (_software)
        _software->setTemporalWeightMode(mode);
}

int DeviceScreenWrapper::temporalWeightMode() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->temporalWeightMode();
    else if (_software)
        return _software->temporalWeightMode();
    return 0;
}

void DeviceScreenWrapper::setTemporalDecay(float decay)
{
    if (_useGPU && _gpuWindow)
        _gpuWindow->setTemporalDecay(decay);
    else if (_software)
        _software->setTemporalDecay(decay);
}

float DeviceScreenWrapper::temporalDecay() const
{
    if (_useGPU && _gpuWindow)
        return _gpuWindow->temporalDecay();
    else if (_software)
        return _software->temporalDecay();
    return 0.5f;
}

#include "moc_devicescreenwrapper.cpp"
