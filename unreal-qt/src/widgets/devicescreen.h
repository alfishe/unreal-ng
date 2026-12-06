#ifndef DEVICESCREEN_H
#define DEVICESCREEN_H

#include <QImage>
#include <QWidget>
#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <cstdint>

#include "emulator/video/paintpacer.h"
#include "emulator/video/painttiming.h"
#include "emulator/video/pictureview.h"
#include "emulator/video/screen.h"  // For DisplayViewport
#include "framehistory.h"
#include "framesource.h"
#include "recordingpicture.h"
#include "crtprofiles.h"

class CRTBeamModel;
class CRTRenderer;

class Emulator;  // Forward declaration
class MouseCaptureController;

namespace Ui
{
class DeviceScreen;
}

class DeviceScreen : public QWidget
{
    Q_OBJECT

signals:
    /// A paint kept a new frame for the recording (setRecordingCapture): takeRecordingPictures has it
    void recordingPictureReady();

public:
    explicit DeviceScreen(QWidget* parent = nullptr);
    ~DeviceScreen() override;

public:
    /// `aspect`: width : height the picture is drawn in; 0 = the CRT frame's 352:288 (every machine raster).
    /// A video card's own picture (the VDAC2's FT812) has square pixels and gives its own
    void init(uint16_t width, uint16_t height, void* buffer, float aspect = 0.0f);
    void detach();

    /// Largest ratio-conforming geometry inside the parent widget, centered.
    /// Grow-capable replacement for the shrink-only conformToAspectRatio when
    /// the framebuffer geometry changes (model/video-mode switch).
    void fitToParent();

    /// When set, paintEvent pulls the frame due now (Screen::CopyFrameAt) into an owned backing image via this
    /// callback instead of reading the emulator's live framebuffer, which the emulation thread overwrites
    /// concurrently and causes mid-frame tearing. A frame due later gets its own repaint
    /// Smooth motion (ScreenFrames::smooth, UNREAL_SMOOTH_MOTION overrides it) with the frames in order: a repaint every
    /// refresh while frames come, each with the picture for its time (smoothmotion.h, the CPU reference)
    void setFrameSource(ScreenFrames source);
    void setFrameSource(FrameSourceFn frameSource) { setFrameSource(ScreenFrames{std::move(frameSource)}); }
    /// The game's picture cadence from its profile (nullptr: none): with Mode::Interpolate, the steps between the
    /// game's own pictures
    void setGameVideo(const smoothmotion::GameVideo* game) { _smooth.SetGame(game); }
    /// Smooth motion's counters for the automation (presenter "software", the CPU reference)
    WindowPresentStats presentStats() const;

    /// Thread-safe cut of every paint path into the emulator's framebuffer
    /// (the tear-free provider captures raw Screen*/EmulatorContext* pointers,
    /// the legacy wrapper borrows the live buffer). Safe to call from the
    /// MessageCenter worker; paints after it simply find no source.
    void clearFrameSource();

public:
    /// Native display size. Fixed: the widget keeps the standard 352x288 (11:9) framing
    /// whatever the framebuffer or viewport is, so overscan options never resize or
    /// re-proportion the window - the (cropped) framebuffer is scaled into this frame.
    static constexpr int kNativeWidth = 352;
    static constexpr int kNativeHeight = 288;

    QSize sizeHint() const override { return QSize(kNativeWidth, kNativeHeight); }

public slots:
    void refresh();
    void handleExternalKeyPress(QKeyEvent* event);
    void handleExternalKeyRelease(QKeyEvent* event);
    void prepareForShutdown();  // Block refreshes during shutdown

public:
    /// Also retargets Kempston Mouse input (capture is released on change)
    void setEmulator(std::shared_ptr<Emulator> emulator);

    void setDisplayViewport(const DisplayViewport& viewport)
    {
        _displayViewport = viewport;
        _hasViewport = true;

        // Flush temporal cache - old frames had different geometry
        _frameHistory.clear();

        // Aspect ratio is fixed (see sizeHint) - only the source rectangle changes
        update();  // Trigger repaint with new viewport
    }

    /// The part of the frame shown (the window setting `view`); the picture's shape follows the cut and the widget
    /// re-fits itself to it. Full is the shape init gave
    void setPictureView(PictureView::Mode mode);
    PictureView::Mode pictureView() const { return _pictureView; }
    /// View > Integer Scaling: any size shows the picture at the largest whole multiple of device pixels that fits
    void setIntegerScale(bool on);

    /// Copy of the currently presented frame (viewport-cropped), for screenshots.
    /// Null image when no framebuffer is attached.
    QImage grabFramebuffer();

    /// The picture as the window draws it (temporal blending, CRT effects) at `pictureHeight` device pixels in the
    /// window's shape: a recording's or a screenshot's own size. Null when no frame is there yet
    QImage renderPicture(int pictureHeight);
    /// The emulated frame number of the picture drawn last (renderPicture, paint; 0: not known)
    uint64_t preparedFrameNumber() const { return _preparedFrame; }

    /// The window recording's capture: each new frame a paint draws is kept (the painted image itself, shared, no
    /// copy and no second composition) until takeRecordingPictures; off drops what is kept
    void setRecordingCapture(bool enabled);
    /// The painted frames not taken yet, oldest first, appended to `out`
    void takeRecordingPictures(std::vector<RecordingPicture>& out);

    void clearDisplayViewport()
    {
        _hasViewport = false;

        // Flush temporal cache - geometry changed
        _frameHistory.clear();

        update();
    }

    // Temporal blending (gigascreen flicker smoothing)
    void setTemporalBlendingEnabled(bool enabled);
    bool temporalBlendingEnabled() const { return _temporalEnabled; }
    void setTemporalHistorySize(int frames);
    int temporalHistorySize() const { return _frameHistory.historySize(); }
    void setTemporalWeightMode(int mode);
    int temporalWeightMode() const { return _temporalWeightMode; }
    /// Exponential weights: each older frame's share of the newer one (0.1..0.9)
    void setTemporalDecay(float decay);
    float temporalDecay() const { return _temporalDecay; }

    // CRT effects (CRTRenderer / CRTBeamModel: the same picture as the GPU screen, bit for bit)
    void setCRTEffectsEnabled(bool enabled);
    bool crtEffectsEnabled() const { return _crtEnabled; }
    void setCRTProfile(CRTProfile profile);
    /// New values of the profile's parameters, the CRT switch kept
    void setCRTParams(const CRTProfileParams& params);
    void setCRTProfile(const CRTProfileParams& params);
    CRTProfile crtProfile() const { return _crtParams.profile; }
    const CRTProfileParams& crtParams() const { return _crtParams; }

    /// Host mouse capture (owned by the screen wrapper): mouse, wheel, focus and
    /// the release key go there first
    void setMouseCapture(MouseCaptureController* capture) { _mouseCapture = capture; }

    /// Framebuffer area currently drawn into the widget (viewport-cropped), in emulated pixels
    QRectF displaySourceRect() const;
    /// The picture's device pixels: from the widget's top left, a whole multiple of the source when the window was
    /// sized for one (PictureFit); the widget may be a pixel or two larger (fractional scaling)
    QSize pictureDevicePixels() const;

protected:
    void paintEvent(QPaintEvent* event) override;

    bool event(QEvent* event) override;
    /// Tab / Shift+Tab are machine keys here (Flex Navigator switches panels with Tab), not Qt's focus
    /// traversal: QWidget::event offers them to focusNextPrevChild first and calls keyPressEvent only when
    /// that refuses. Refusing keeps the key for the machine and the focus on the screen
    bool focusNextPrevChild(bool) override { return false; }
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

    void resizeEvent(QResizeEvent* event) override;
    void conformToAspectRatio();  // Shrink current size to the aspect ratio (safety net for external resizes)
    using QWidget::heightForWidth;  // Bring method declaration from QWidget
    int heightForWidth(int width);

private:
    Ui::DeviceScreen* ui = nullptr;

    QRectF devicePixelsRect;
    QImage* devicePixels = nullptr;
    QImage _latchedFrame;           // Owned backing store filled via _frameSource
    FrameSourceFn _frameSource;     // Tear-free frame provider (empty = legacy live-buffer path)
    NextFrameSourceFn _nextFrameSource;  // The frames in order, for smooth motion
    PaintPacer _paintPacer;  // when the next paint comes: the next frame's target, or a refresh on (smooth motion)
    mutable std::mutex _frameSourceMutex;  // Guards _frameSource, _nextFrameSource + devicePixels across threads

    // Smooth motion (GUI thread)
    bool smoothActive() const;
    smoothmotion::SmoothMotion _smooth;
    DisplayRate _displayRate = DisplayRate::Keep;  // ScreenFrames::displayRate: reported, not done (no presenter)
    // Smooth motion auto (View > Video Synchronization): no VRR and no display switch here, so interpolate unless the
    // display's own rate fits the machine's
    void updateVideoSync();
    bool _smoothAuto = false;
    /// The interpolation's pictures take most of a refresh to draw: the cheap interpolation instead, then the blend
    /// (SmoothGuard), for a while (tried again after SmoothGuard's wait) or until the frame source is set again
    SmoothGuard _smoothGuard;
    bool _smoothSteppedDown = false;
    bool _smoothTooSlow = false;
    VideoSync _sync = VideoSync::Off;
    std::string _syncReason;
    FrameRateMeter _frameRate;   // the machine's rate from the shown frames' targets
    FrameClockSource _shownClock = FrameClockSource::None;  // the clock that timed the frame drawn last
    uint64_t _preparedSerial = 0;   // the frame preparePicture() took last (0: none, the legacy buffer)
    /// The version of the pixels preparePicture() returned (0: none known: an interpolated picture, the temporal
    /// blend, the legacy buffer) and their geometry
    uint64_t _preparedContent = 0;
    PictureGeometry _preparedGeometry;
    /// ... of the picture the last paint of the whole widget left on it: a frame of the same version and geometry
    /// repeats it (frameRepeatsPicture)
    uint64_t _paintedContent = 0;
    PictureGeometry _paintedGeometry;
    uint64_t _latchedContent = 0;   // the version of the pixels in _latchedFrame (0: none known)
    struct PushedContent
    {
        uint64_t serial = 0;
        uint64_t content = 0;
    };
    std::array<PushedContent, 16> _smoothPushed{};  // the versions of the frames pushed into _smooth (a ring)
    size_t _smoothNextPushed = 0;
    uint64_t pushedContent(uint64_t serial) const;
    /// Under _frameSourceMutex: the frame due at `now` into _latchedFrame, metered for the machine's rate, smooth
    /// motion fed, the next paint scheduled. false: no frame (no source, none due yet)
    bool takeFrameLocked(int64_t now, PresentFrameInfo& info);
    /// A frame came, or a frame's time is here: a paint, unless the frame due repeats the picture on screen
    void frameDue();
    bool frameRepeatsPicture();
    uint64_t _preparedFrame = 0;    // its emulated frame number (0: not known)
    int64_t _preparedTargetNs = 0;  // its target: paintEvent times its paint against it
    PaintTiming _paintTiming;   // the new frames' paint times: the report's numbers (no screen times here)
    bool _shownAtOnce = false;  // low-latency video (feature lowlatency) timed it: each frame at once, no smooth motion
    uint64_t _meteredSerial = 0; // the last frame pushed into it
    QImage _nextFrame;    // a frame on its way into _smooth
    QImage _smoothFrame;  // the picture drawn
    smoothmotion::SmoothMotion::Result _smoothShown;  // what _smoothFrame is made of

    static constexpr double kNativeRatio = static_cast<double>(kNativeWidth) / static_cast<double>(kNativeHeight);
    double ratio = kNativeRatio;  // the shape the picture is drawn in (init)

    std::shared_ptr<Emulator> _emulator = nullptr;  // Reference to emulator for UUID tagging
    bool _isShuttingDown = false;  // Flag to block refreshes during shutdown

    double _baseRatio = kNativeRatio;  // the shape init gave: what view "full" draws in
    PictureView::Mode _pictureView = PictureView::Mode::Full;
    bool _integerScale = true;        // View > Integer Scaling (PictureFit::Fit's wholeOnly)
    PictureGeometry _frameGeometry;   // the geometry latched with the frame last drawn (GUI thread)
    void applyPictureViewRatio();     // ratio from the cut; re-fits the widget when it changed

    // Viewport cropping for overscan mode
    DisplayViewport _displayViewport;
    bool _hasViewport = false;

    // Temporal blending
    FrameHistory _frameHistory;
    QImage _blendedFrame;
    bool _temporalEnabled = false;
    int _temporalWeightMode = 0;
    float _temporalDecay = 0.5f;

    uint64_t _historySerial = 0;  ///< the frame pushed into _frameHistory last (0: the legacy buffer's)

    /// The frame to draw now (the latched frame, smooth motion's, the blend), null when none: shared by the window's
    /// paint and renderPicture. `legacyCopy` holds the legacy buffer's copy
    const QImage* preparePicture(QImage& legacyCopy);

    // CRT effects: one composer per output size (the window's, a recording's), each keeps its tables for its size
    struct Composer
    {
        std::unique_ptr<CRTRenderer> renderer;
        std::unique_ptr<CRTBeamModel> model;  ///< the shader models (crt-lottes, ...)
        QImage frame;
        std::vector<QImage> spares;  ///< frames a recording held: drawn into again once it lets them go
        /// What `frame` was composed from (CRTRenderer path only): the same picture at the same layout and CRT
        /// settings composes the same frame, so a still screen or a repaint for the HUD on top skips the work
        std::vector<uint8_t> composedPicture;
        QSize composedOut;
        QRect composedSource;
        QSize composedFrameSize;
        uint64_t composedRevision = 0;
        bool composedValid = false;
    };
    bool composePicture(Composer& composer, const QImage& picture, QSize pixels);
    Composer _windowComposer;
    Composer _pictureComposer;
    bool _recordCapture = false;
    uint64_t _capturedSerial = 0;                 ///< the last frame kept for the recording (a repaint keeps none)
    std::vector<RecordingPicture> _recordPictures;  ///< painted frames the recorder has not taken yet
    bool _crtEnabled = false;
    CRTProfileParams _crtParams;
    uint64_t _crtRevision = 0;  ///< bumped on every change of _crtEnabled / _crtParams (Composer reuse)

    MouseCaptureController* _mouseCapture = nullptr;  // host mouse capture (owned by DeviceScreenWrapper)
};

#endif  // DEVICESCREEN_H
