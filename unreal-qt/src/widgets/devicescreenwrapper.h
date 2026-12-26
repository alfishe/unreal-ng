#pragma once

#include <QEvent>
#include <QWidget>
#include <QPointer>
#include <QImage>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "emulator/video/pictureview.h"
#include "emulator/video/screen.h"
#include "emulator/video/windowview.h"
#include "crtprofiles.h"
#include "framesource.h"
#include "recordingpicture.h"
#include "slangpresetrunner.h"

class QPainter;

class Emulator;
class DeviceScreen;
class DeviceScreenGLWindow;
class MouseCaptureController;

/// @brief Unified wrapper for DeviceScreen implementations.
/// Automatically selects GPU or software backend based on platform capabilities.
/// All calls delegate to the active implementation transparently.
class DeviceScreenWrapper : public QObject
{
    Q_OBJECT

signals:
    void screenInitialized();
    /// The native picture size changed: a new framebuffer (video mode) or another crop
    void pictureGeometryChanged();
    /// A drop: its local files, or none and why (DropPaths)
    void filesDropped(const QStringList& paths, const QString& refusal);
    /// A drag came in: its first local file, or none and why ("" both: no file in it)
    void dragEntered(const QString& filePath, const QString& refusal);
    void dragLeft();
    /// After every refresh(): windows that must show the same moment as the
    /// screen (FT812 Debug) refresh with it
    void refreshed();
    /// The software screen's paint kept a new frame for the window recording (setRecordingCapture)
    void recordingPictureReady();

public:

public:
    /// @brief Create wrapper with auto-detection (GPU if available, else software)
    explicit DeviceScreenWrapper(QWidget* parent = nullptr);

    /// @brief Create wrapper with explicit mode selection
    /// @param parent Parent widget
    /// @param useGPU true = force GPU (falls back to software if unavailable), false = force software
    DeviceScreenWrapper(QWidget* parent, bool useGPU);

    ~DeviceScreenWrapper();

    /// @brief Initialize with framebuffer dimensions and memory
    /// `aspect`: width : height the picture is drawn in; 0 = the CRT frame's 352:288 (every machine raster).
    /// A video card's own picture (the VDAC2's FT812) has square pixels and gives its own
    void init(uint16_t width, uint16_t height, void* buffer, float aspect = 0.0f);
    /// @brief Initialize with an emulator's framebuffer, in the shape the screen shows it (see PictureAspect)
    void init(const FramebufferDescriptor& framebuffer, const Screen& screen);
    /// @brief Width : height a screen's current picture is drawn in: its own for a video card's picture
    /// (square pixels), 0 (the CRT frame's 352:288) for the machine's raster
    static float PictureAspect(const FramebufferDescriptor& framebuffer, const Screen& screen);
    /// @brief The shape init() was given (0 = the CRT frame's 352:288)
    float pictureAspect() const { return _pictureAspect; }

    /// @brief Detach from current framebuffer
    void detach();

    /// @brief Request screen refresh
    void refresh();

    /// @brief Set the frame source: the frame due at a time, tear-free, and the frames in order for smooth motion
    /// (framesource.h)
    void setFrameSource(ScreenFrames source);
    void setFrameSource(FrameSourceFn fn) { setFrameSource(ScreenFrames{std::move(fn)}); }
    /// @brief The game's picture cadence from its profile (nullptr: none), kept across frame sources
    void setGameVideo(const smoothmotion::GameVideo* game);

    /// @brief Thread-safe cut of the frame source and legacy live-buffer path.
    /// Safe to call from the MessageCenter worker while an emulator instance
    /// is being destroyed (cuts every paint path into freed framebuffer memory).
    void clearFrameSource();

    /// @brief Associate emulator instance for keyboard routing
    void setEmulator(std::shared_ptr<Emulator> emulator);

    /// @brief Set display viewport cropping
    void setDisplayViewport(const DisplayViewport& viewport);

    /// @brief Associate HUD overlay for GPU/software rendering
    void setHudOverlay(class HudOverlay* overlay);
    /// Draw over the picture and the HUD (handheld mode: the on-screen keyboard); the GPU screen only, false on the
    /// software one
    bool setOverlayPainter(std::function<void(QPainter&, int width, int height)> painter);
    /// The pointer goes to the overlay first (see DeviceScreenGLWindow::setOverlayPointer)
    void setOverlayPointer(std::function<bool(QEvent::Type, const QPointF&, int width, int height)> pointer);
    /// The overlay changed: draw again (a paused machine sends no frames)
    void updateOverlay();

    /// @brief Clear display viewport (show full frame)
    void clearDisplayViewport();

    /// @brief The part of the frame shown: full, the working picture or the layers' content (window setting `view`)
    void setPictureView(PictureView::Mode mode);
    PictureView::Mode pictureView() const { return _pictureView; }

    /// @brief View > Integer Scaling: any window size shows the picture at a whole multiple of device pixels
    void setIntegerScale(bool on);
    bool integerScale() const { return _integerScale; }

    /// @brief A window change in steps runs: the screen presents none of them, then the result at once
    /// (DeviceScreenGLWindow::holdPresents; the software screen paints once its layout is done anyway)
    void holdPresents(bool hold);

    /// @brief Check if a viewport is currently set
    bool hasViewport() const { return _hasViewport; }

    /// @brief Get current viewport (valid only if hasViewport() is true)
    const DisplayViewport& displayViewport() const { return _displayViewport; }

    /// @brief Prepare for application shutdown
    void prepareForShutdown();

    /// @brief Handle external key press
    void handleExternalKeyPress(QKeyEvent* event);

    /// @brief Handle external key release
    void handleExternalKeyRelease(QKeyEvent* event);

    /// @brief Grab current framebuffer as QImage
    QImage grabFramebuffer();

    /// @brief Get native size hint
    QSize sizeHint() const;

    /// @brief Largest ratio-conforming geometry inside the parent widget, centered.
    /// Software backend: delegates to DeviceScreen::fitToParent() (grow-capable).
    /// GPU backend: the container fills the parent completely; the GL shader
    /// letterboxes to the native aspect ratio internally, so no resize dance is needed.
    void fitToParent();

    /// @brief Get the underlying widget for layout purposes
    QWidget* widget() const { return _widget; }

    /// @brief Where the picture is drawn, in global screen coordinates (letterbox
    /// excluded), and which framebuffer area it shows: windows drawn in the
    /// screen's scale (FT812 Debug) line their rows up with it
    QRect pictureGlobalRect() const;
    QRectF pictureSourceRect() const;
    /// @brief The picture as this screen draws it, for the automation's screenshot source "window" (WindowView):
    /// letterbox excluded, CRT shader and HUD included, in device pixels. GUI thread only
    /// @p hud false leaves the HUD out (the window recording; the GPU screen only)
    /// @p pictureHeight > 0: the picture alone at that height in device pixels (GPU and software screen; no HUD)
    bool grabWindowView(WindowViewGrab& out, std::string& error, bool hud = true, int pictureHeight = 0);
    /// The window's picture as the renderer produced it (no HUD), without the copies grabWindowView makes: the
    /// window recorder's per-frame call on the GUI thread, where every millisecond counts. The format is the
    /// renderer's own (the alpha is not set: the picture is opaque)
    bool grabWindowPicture(QImage& image, std::string& error, int pictureHeight);
    /// The GPU window's recording capture (DeviceScreenGLWindow::setRecordingCapture): each new frame it presents is
    /// drawn for the recording and read back without waiting. The software screen keeps the frames its paints draw
    /// (DeviceScreen::setRecordingCapture) when no picture height is asked. False: the pictures are drawn on request
    /// (grabWindowPicture)
    bool setRecordingCapture(bool enabled, int pictureHeight);
    /// The file's frame for the GPU window to compose its captures into (DeviceScreenGLWindow::setRecordingFrame)
    void setRecordingFrame(const RecordingFrameLayout& layout);
    /// The captured pictures not taken yet, oldest first, appended to `out`
    void takeRecordingPictures(std::vector<RecordingPicture>& out);
    /// The recording's picture drawn now: the GPU window's capture way taken at once (the capture on: a frame the
    /// GPU composed or a picture read back), else grabWindowPicture. `number`: the emulated frame of the picture (0:
    /// not known)
    bool grabRecordingPicture(RecordingPicture& picture, std::string& error, int pictureHeight);

    /// @brief Host mouse capture of this screen (both backends); owned by the wrapper
    MouseCaptureController* mouseCapture() const { return _mouseCapture; }

    /// @brief Returns true if GPU-accelerated rendering is active
    bool isGPUAccelerated() const { return _useGPU; }

    /// @brief Check if GPU acceleration is available on this system
    static bool isGPUAvailable();
    /// Asks again (a session, display or adapter change). @return the answer or the GPU's renderer changed
    static bool recheckGPUAvailable();
    /// What the GPU screen draws with: "gl" / "vulkan"; "" for the software screen
    std::string activeRenderer() const;

    /// @brief Enable/disable CRT effects (GPU mode only)
    void setCRTEffectsEnabled(bool enabled);
    bool crtEffectsEnabled() const;

    /// @brief Set CRT profile by enum
    void setCRTProfile(CRTProfile profile);
    /// @brief Set CRT profile with custom parameters
    void setCRTProfile(const CRTProfileParams& params);
    /// @brief Get current CRT profile
    CRTProfile crtProfile() const;
    /// @brief Get current CRT profile parameters
    CRTProfileParams crtParams() const;
    /// New values of the profile's parameters (curvature, scanlines, ...): the profile, the switch and a custom shader
    /// stay
    void setCRTParams(const CRTProfileParams& params);

    /// The active libretro preset's parameters (GPU only; none without a preset)
    std::vector<SlangPresetRunner::Parameter> presetParameters() const;
    bool setPresetParameter(const QString& name, float value);
    void resetPresetParameters();
    /// The values set on the active preset, for a backend switch and the settings
    std::map<QString, float> presetOverrides() const;
    void setPresetOverrides(const std::map<QString, float>& overrides);

    /// @brief Load custom shader from file
    bool loadCustomShader(const QString& name);
    /// The custom shader shown in place of the built-in CRT (empty: none; always empty without the GPU)
    QString customShader() const;
    /// @brief Get list of available custom shaders
    static std::vector<QString> availableShaders();

    /// The presenter's on-screen timing and smooth motion's counters (the automation's `present`)
    WindowPresentStats presentStats() const;

    /// @brief Enable/disable temporal blending (gigascreen smoothing)
    void setTemporalBlendingEnabled(bool enabled);
    bool temporalBlendingEnabled() const;
    /// @brief Set temporal history size (2-5 frames)
    void setTemporalHistorySize(int frames);
    int temporalHistorySize() const;
    /// @brief Set temporal weight mode (0=equal, 1=exponential)
    void setTemporalWeightMode(int mode);
    int temporalWeightMode() const;
    /// @brief Exponential weights: each older frame's share of the newer one (0.1..0.9)
    void setTemporalDecay(float decay);
    float temporalDecay() const;

protected:
    /// GPU backend: Tab / Shift+Tab that reach the window container (the container has the Qt focus while the
    /// native focus is still in the main window) go to the GL window instead of moving the focus
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QPointer<QWidget> _widget;  // Guarded: the parent may destroy the widget before the wrapper
    DeviceScreen* _software = nullptr;
    DeviceScreenGLWindow* _gpuWindow = nullptr;  // QOpenGLWindow for tear-free vsync
    HudOverlay* _hudOverlay = nullptr;
    bool _useGPU = false;

    void setupMouseCapture();
    MouseCaptureController* _mouseCapture = nullptr;  // QObject child of the wrapper
    std::weak_ptr<Emulator> _emulator;                // the machine the mouse settings come from

    // Track viewport state for getters
    DisplayViewport _displayViewport;
    bool _hasViewport = false;
    PictureView::Mode _pictureView = PictureView::Mode::Full;
    bool _integerScale = true;
    float _pictureAspect = 0.0f;
};
