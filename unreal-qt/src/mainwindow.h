#pragma once

#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QKeyEvent>
#include <QMainWindow>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QMutex>
#include <QPointer>
#include <QResizeEvent>
#include <QSettings>
#include <QTimer>
#include <functional>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "common/modulelogger.h"
#include "debugger/debuggerwindow.h"
#include "emulator/emulator.h"
#include "emulator/emulatorbinding.h"
#include "emulator/emulatormanager.h"
#include "emulator/zxpoly/zxpolygroup.h"
#include "emulator/media/mediatargets.h"
#include "emulator/soundmanager.h"
#include "emulator/state/statenode.h"
#include "logviewer/logwindow.h"
#include "menumanager.h"
#include "common/displayrefreshrate.h"
#include "statusbarmanager.h"
#include "toolbarmanager.h"
#include "tape/tapemanagerwindow.h"
#include "media/mediapanelwindow.h"
#include "network/networkwindow.h"
#include "network/trafficwindow.h"
#include "debugger/vdac2/ft812debugwindow.h"
#include "ui/intparametersdialog.h"
#include "ui_mainwindow.h"
#include "widgets/devicescreenwrapper.h"
#include "hud/core/hudtheme.h"

#ifdef ENABLE_AUTOMATION
// Avoid name conflicts between Python and Qt "slot"
#undef slots
#include "automation/automation.h"
#define slots Q_SLOTS
#endif  // ENABLE_AUTOMATION

class AudioSettingsWidget;
class MidiActivityWindow;
class HostControllers;
class SurfaceTargets;
class ControllersDialog;
class ControllerToast;
class GuiActions;
class SlotChangeController;
struct StateTransferRequest;
class SlotsWindow;
class NextLayersWindow;
class HandheldMenu;
class HandheldPad;
class OsdKeyboardWindow;
class HudOverlayWrapper;
class HudModel;
class TtdWidget;
#ifdef ENABLE_RECORDING
class VideoRecordingWidget;
class RecordingWidget;
#endif
class DockingManager;

namespace guicontrol
{
class Host;
}

QT_BEGIN_NAMESPACE
namespace Ui
{
class MainWindow;
}
QT_END_NAMESPACE

/// Where an emulator instance adopted by the main window came from
enum class EmulatorOrigin
{
    CreatedByGui,  ///< This window created it (startup, model switch): user preferences apply
    Adopted        ///< Created elsewhere (WebAPI / MCP / CLI), picked up by the GUI: left as it is
};

class MainWindow : public QMainWindow, public Observer
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);

    /// Where a file to open comes from: it decides how a question is asked and a refusal is told
    enum class LoadOrigin
    {
        Interactive,  ///< a menu or a dialog: a slot chooser at the cursor, a refusal in a message box
        Drop,         ///< drag and drop: the chooser at the cursor, the refusal in the status bar (the drag showed it)
        Unattended,   ///< the command line, the CLI's open: no question (the chooser's first entry), the log
    };

    /// A file named on the command line. zxpolyModel: machine of a ZX-Poly group
    /// (skips the model question); a .trd/.scl with it boots as a ZX-Poly disk
    void openFromCommandLine(const QString& filePath, const QString& zxpolyModel);
    /// The headless runner (--script without a file): the machine the Machine menu picks, as Start does
    void startEmulatorIfNone() { handleStartEmulator(); }
    /// The GUI control plane (docs/inprogress/2026-11-07-gui-control-plane): the host, the main window and the
    /// debugger as `window` nodes. tcpPort: -1 none (the environment may still turn it on), 0 any free port
    void startGuiControl(int tcpPort, const QString& tcpBind);

    /// A machine of this model and RAM when none runs (Steam Deck Game Mode: a Pentagon 128K)
    void startEmulatorIfNone(const std::string& model, uint32_t ramKb)
    {
        if (_emulator)
            return;
        _nextEmulatorModel = model;
        _nextEmulatorRamKb = ramKb;
        toggleEmulatorStartStop();
        _nextEmulatorModel.clear();
        _nextEmulatorRamKb = 128;
    }
    /// The headless runner's end: closes as the window's close does, without the unsaved media question (the media
    /// policy decides, as for an unattended open)
    void closeUnattended()
    {
        _unattendedClose = true;
        close();
    }
    virtual ~MainWindow() override;

    // Disable object copy
    MainWindow(const MainWindow&) = delete;
    // Public screen refresh helper (called by TtdWidget on scrub)
    void refreshViewport();
    std::shared_ptr<Emulator> activeEmulator() const { return _emulator; }

    /// The window recording (the picture as the window draws it: CRT shaders, temporal processing), for the recording
    /// panel. Same recorder the automation planes use; the recorder is made on first use
    class WindowRecorder* windowRecorder();
    /// The screen the window recording draws (the window's current one: switching the GPU re-creates it)
    class DeviceScreenWrapper* windowRecorderScreen() const { return _screenWrapper; }

    // region <Slots>
private slots:
    void toggleEmulatorStartStop();
    void tryAdoptRemainingEmulator();
    void handleTtdToggled(bool visible);
    void adjustWindowHeightForTtdWidget();
#ifdef ENABLE_RECORDING
    void adjustWindowHeightForRecordingWidget();
    void openAdvancedRecordingDialog();
#endif
    void handleMessageScreenRefresh(int id, Message* message);
    void handleVideoModeChanged(int id, Message* message);
    void handleSystemReset(int id, Message* message);
    void handleMediaChangesState(int id, Message* message);
    void handleFileOpenRequest(int id, Message* message);
    void handleEmulatorStateChanged(int id, Message* message);
    void handleEmulatorInstanceDestroyed(int id, Message* message);
    void handleEmulatorInstanceCreated(int id, Message* message);
    void handleAnyEmulatorStarted(int id, Message* message);
    void handleEmulatorSelectionChanged(int id, Message* message);
    /// An automation session took, released or lost control of an emulator (any thread): the guard re-reads it
    void handleRunControlChanged(int id, Message* message);
    void handleFeatureChanged(int id, Message* message);
    /// The toolbar's Take Back Control and the HUD's REMOTE indicator follow the guard
    void updateRemoteControlUi();
    void openFileDialog();
    void openSnapshotDialog();
    void openZXPolyDialog();

    void openTapeDialog();
    void openDiskDialog();
    void openSpecificFile(const QString& filepath);
    /// Open a file by type. mountOnly: a disk is mounted without the TR-DOS autostart (Shift+drop)
    void loadFile(const QString& filePath, bool mountOnly = false, LoadOrigin origin = LoadOrigin::Interactive);
    /// Save a snapshot: the dialog offers the formats this machine can be saved in now, `preferred` ("szx", "z80", "sna") first
    void saveSnapshotDialog(const QString& preferred);
    void saveDiskDialog();
    void saveDiskAsTRDDialog();
    void saveDiskAsSCLDialog();
    void saveDiskAsUDIDialog();
    void resetEmulator();      // Soft: the reset button
    void hardResetEmulator();  // Hard: a power cycle (the ZX Next boots its firmware again)
    void requestMni();  // Machine -> MNI: NMI + service monitor (plain NMI on other models)
    void handleFullScreenShortcut();

    // Menu action handlers
    void handleStartEmulator();
    void handlePauseEmulator();
    void handleResumeEmulator();
    void handleStopEmulator();
    void handleSpeedMultiplierChanged(int multiplier);
    void handleTurboModeToggled(bool enabled);
    void handleTapeTrapsToggled(bool enabled);
    void handleTurboTapeToggled(bool enabled);
    void handleFastDiskToggled(bool enabled);
    void handleAutostartDisksToggled(bool enabled);
    void handleContentionToggled(bool enabled);
    void handleLowLatencyToggled(bool enabled);
    void handleFrontPanelTurboToggled(bool on);
    void handleFrontPanelCpmToggled(bool on);
    void handleStepIn();
    void handleStepOver();
    /// Step out / run to the cursor: the actions run.step_out / run.to_cursor (the disassembly's cursor row as its addr)
    /// on the instance's actions worker
    void handleStepOut();
    void handleRunToCursor();
    void submitGuiAction(const char* id, StateNode params = StateNode::Object());
    /// A step of the card in front of the Embedded debugger (`kind` in / over / out / to): false with the main CPU in
    /// front or the debugger hidden (the step is the main CPU's as before)
    bool cardStepInDebugger(const char* kind, uint16_t address = 0);
    // Debug menu: breakpoints and the debugger's panes
    void handleToggleBreakpoint();
    void handleClearAllBreakpoints();
    void handleShowBreakpoints();
    void handleShowRegisters();
    void handleShowMemory();
    void handleToolBarToggled(bool visible);
    void handleScaleRequested(int scale);
    void handleScreenshotRequested();
    void handleSaveScreenshotRequested();
    void handleStatusBarToggled(bool visible);
    void handleHudOverlayToggled(bool visible);
    void handleGpuAccelerationToggled(bool enabled);
    /// View > Renderer / the automation's renderer: kept (View/Renderer), the GPU screen made anew when it draws
    /// with another one
    void handleRendererChanged(const QString& renderer);
    /// View/Renderer into the screen's wish before the first screen is made (UNREAL_RENDERER, when set, wins)
    void restoreRendererSetting();
    void updateRendererMenu();
    /// The screen made anew on the GPU or the software one (the picture's settings carry over); `force`: also when it
    /// already runs there (the GPU changed under it)
    void rebuildScreen(bool gpu, bool force);
    /// The GPU asked again on a session, display or adapter change (mainwindow_display.cpp): the screen follows it
    /// without a restart, View > GPU Acceleration stays the user's wish
    void watchDisplayChanges();
    void unwatchDisplayChanges();
    void scheduleGpuRecheck(const char* why);
    void recheckGpu();
    void handleCrtEffectsToggled(bool enabled);
    void handleCrtProfileChanged(int profileIndex);
    void handleCrtShaderChanged(const QString& name);
    static int crtProfileIndex(CRTProfile profile);  ///< the entry of View > CRT Profile
    void handleTemporalBlendingToggled(bool enabled);
    /// View > Video Synchronization: the shown instance's [VIDEO] settings (ApplyVideoSync), kept in View/VideoSync
    void handleVideoSyncToggled(bool on);
    /// Tools > Video Synchronization: the window with the step in effect, live
    void handleVideoSyncWindowRequested();
    void handleDebuggerToggled(bool visible);
    void handleExternalDebuggerRequested(const QString& program);
    void handleDebuggerVisibilityChanged(bool visible);
    void handleLogWindowToggled(bool visible);
    void handleTapeManagerToggled(bool visible);
    void handleMediaPanelToggled(bool visible);
    void handleNetworkWindowToggled(bool visible);
    void handleSlotsWindowToggled(bool visible);
    void handleNextLayersToggled(bool visible);
    void handleOsdKeyboardToggled(bool visible);
    /// Handheld mode: a pad's UI verb (HandheldPad::Verb) to the menu or the on-screen keyboard
    void handleHandheldVerb(int verb);
    /// Handheld mode: the UI takes the pads while the menu or the keyboard is up
    void updateHandheldGrab();
    /// Handheld mode: the on-screen keyboard drawn over the game by the screen (again after the screen is remade)
    void installHandheldOverlay();
    void handleMidiActivityToggled(bool visible);
    void handleTrafficWindowToggled(bool visible);
    void handleFt812DebugToggled(bool visible);
    /// Dock the FT812 Debug window level with the picture (opening: also when undocked)
    void placeFt812DebugWindow(bool opening);
    void handleImportAudioTapeRequested();  // tape-audio-bridge §7.3
    void handleIntParametersRequested();
    void handleAudioSettingsRequested();
    void handleTemporalEffectsRequested();
    void handleHudSettingsRequested();
    void handleOverscanModeToggled(bool enabled);
    void handleViewportChanged(int presetIndex);
    void handleMachineModelChangeRequested(const QString& modelShortName);
    /// Replace the running machine by `modelName` / `ramSize` (the media follow);
    /// no question asked. False when it did not happen (the user was told why)
    bool switchMachineModel(const std::string& modelName, uint32_t ramSize);
    /// Machine > Transfer State To: an open instance is checked first and the user confirms what would move; a new
    /// machine is created at once. The report shows what was copied, dropped or refused, and offers to show the target
    void transferMachineState(const StateTransferRequest& request);
    /// Play an RZX recording: another model is replaced by the recording's first
    /// (as for an SZX); false when it did not start (the user was told why)
    bool playRzxFile(const std::string& file);
    void handleStopRzxRequested();
    void handleZXPolyConfigurationRequested(const QString& configurationName);

    // Toolbar (transport) handlers
    void handleStartOrResumeRequested();
    void handleRestartRequested();
    /// Debug > Time Travel: the black box setting changed (saved already); applied to the bound instance
    void handleBlackBoxSettingChanged();
#ifdef ENABLE_RECORDING
    void handleVideoRecordingRequested();
    void handleVideoRecordingToggled(bool visible);
    void handleQuickRecord(const QString& presetName);
#endif
    void updateMenuStates();

    // Binding state handler
    void onBindingStateChanged(EmulatorStateEnum state);
    // endregion <Slots>

    // region <QWidget events override>
protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool event(QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    // endregion </QWidget events override>

protected:
    void arrangeWindows();

    /// Resize the window so the emulator screen is shown at an integer scale of its
    /// native (viewport) size, plus menu / toolbar / status bar chrome
    void fitWindowToScreen(int scale);
    /// Native size of the picture now shown (framebuffer cropped by the viewport); 352x288 before any machine
    QSize pictureNativeSize() const;
    /// Resizes the window to the picture at the remembered zoom factor (aspect ratio kept); no-op after a manual resize
    void refitWindowToPicture();
    void scheduleRefit();  // refitWindowToPicture() once the layout has the change
    /// Offers the screen to the automation's screenshot source "window" and display settings (WindowView): after every
    /// new screen wrapper
    void registerWindowView();
    /// The View menu's display settings (GPU, CRT, temporal blending) for the automation. GUI thread
    WindowDisplaySettings windowDisplaySettings() const;
    /// The present part of the settings (the emulator, smooth motion, the policy, the display rate, the presenter)
    void fillPresentSettings(WindowDisplaySettings& s) const;
    /// Apply an automation change (validated by the core) through the View menu's handlers, menu checks in step. GUI thread
    void applyWindowDisplay(const WindowDisplayChange& change);
    /// The active CRT profile's parameters: a libretro preset's own, the built-in profile's (basic, a custom shader's
    /// uniforms), none for the beam models. GUI thread
    CrtParameters crtParameters() const;
    /// Apply an automation change of them (names validated by the core): reset, values, steps. GUI thread
    void applyCrtParameters(const CrtParameterChange& change);
    /// Hand the settings to the core's published copy (WindowView::Publish: the readouts and the toggles), and keep
    /// them in View/* - at once, or coalesced after a burst of changes
    void publishWindowDisplay();
    void schedulePublishWindowDisplay();
    /// The View menu's changes, the side windows and the window state all publish (once, from the constructor)
    void connectWindowDisplayPublishing();
    void publishIfPresentChanged();
    /// QSettings View/*: GPU, CRT profile / shader and its values, blending, scale, HUD and theme (not overscan: the machine's).
    /// UNREAL_QT_VIEW_SETTINGS=off: neither read nor written
    void saveViewSettings() const;
    void restoreViewSettings();
    /// NC_VIDEO_VIEWPORT_CHANGED: the screen crops as the machine's viewport (a change from the WebAPI, an action)
    void handleVideoViewportChanged(int id, Message* message);
    void applyHudTheme(HudThemeId theme);
    void setFullScreen(bool on);
    /// Menu bar, toolbar, status bar and margins around the screen: the window minus the content frame, measured on a laid-out window
    QSize windowChrome();
    /// The smallest the screen may get is the picture at 1x: a pixel is never squeezed; follows every video mode
    void updateScreenMinimumSize();

    /// Switch the emulator's debug instrumentation (debug memory interface, breakpoint
    /// dispatch) on or off - it follows the debugger window's visibility
    void applyDebugInstrumentation(bool enabled);
    /// The debug mode of the adopted emulator is on because the debugger window asked for it: only then does
    /// hiding the window switch it off (an automation client's debug mode, a profiler session, stay)
    bool _debugInstrumentationByUi = false;

    /// Query the refresh rate of the display this window is on and hand it to the
    /// emulator as the upper bound for turbo-mode rendering (re-run on screen change)
    void applyDisplayRefreshRate();
    void adjust(QEvent* event, const QPoint& delta = QPoint{});

private:
    /// UNREAL_QT_STRESS_WINDOWS: a comma-separated list of debugger, ttd, media, network, slots, traffic, midi, tape,
    /// log (or all), opened for the sanitizer stress. Unknown names are logged and skipped
    void openStressWindows(const QString& list);
    /// The TTD panel, the tool bar and the recording panel drop their reference to the unbound instance
    void releasePanelHolders();
    /// A medium (floppy, tape, hard disk, card, CD) into the slot the core's plan
    /// names (media-drop-targets design §4-§6): `slot` when the user picked one,
    /// else the plan's default, else the slot chooser (the call ends there and
    /// comes back with the pick); unattended callers take the first entry
    /// Open a snapshot through the actions worker (media.open): a NEX first boots a fresh Next's NextZXOS, which takes
    /// seconds; the GUI thread is never blocked, a refusal is shown when the worker answers
    void openSnapshotAsync(const QString& filePath);
    void placeMedium(const QString& filePath, const FileClass& fileClass, bool mountOnly, LoadOrigin origin,
                     const std::string& slot = {});
    void refuseFile(const QString& filePath, const QString& reason, LoadOrigin origin);
    /// Several dropped files: floppy images go to the drives in order (A first,
    /// booted last), anything else takes the first file only
    void dropFiles(const QStringList& paths, bool mountOnly);
    /// While a file is dragged over the window: the highlight; nothing takes it:
    /// the red refusal over the screen at once; several slots take it: the drop
    /// zones after a 1.5 s hold
    /// `refusal`: the drag carries no file that can be opened, and why (DropPaths)
    void showDropVerdict(const QString& filePath, const QString& refusal = QString());
    void connectScreenDrops();  ///< the screen window's drag and drop to this window's drop handling
    /// A drop's files (DropPaths): opened after the drop event returns, or why none can be, over the screen
    void onFilesDropped(const QStringList& paths, const QString& refusal);
    void clearDropVerdict();
    void onDropDragLeft();
    /// The screen area in global coordinates (where the overlay goes)
    QRect dropArea() const;
    /// File > Insert Medium...: a file, then the slot chooser with every slot that takes it
    void insertMediumDialog();
    /// Run > Reset / Hard Reset: the reset button (soft) or a power cycle (hard)
    void doReset(bool hard);

    /// The slot chooser / drop zones / refusal over the screen
    class DropTargetOverlay* _dropOverlay = nullptr;
    QTimer _dropHoldTimer;  ///< 1.5 s hold before the drop zones appear
    QString _dragPath;      ///< the file being dragged over the window
    bool _dragActive = false;
    bool _unattendedClose = false;  // closeUnattended: no question on the way out
    /// The placement waiting for the chooser's answer
    struct PendingPlacement
    {
        QString path;
        bool mountOnly = false;
        LoadOrigin origin = LoadOrigin::Interactive;
        bool active = false;
    } _pendingPlacement;

private:
    // Save the last directory path to settings
    void saveLastDirectory(const QString& path);

    // Clean up automation resources
    void cleanupAutomation();

    // Unsubscribe from all message bus events
    void unsubscribeFromMessageBus();

    // Subscribe/unsubscribe from per-emulator-instance events
    void subscribeToPerEmulatorEvents();
    void unsubscribeFromPerEmulatorEvents();
    /// The title's unsaved mark ([*]): some medium of this window's emulator has unsaved changes
    void updateUnsavedMediaMark();
    /// Before the emulator goes: media whose changes the policy leaves to the user (writes.save: ask, or changes
    /// that would be lost) get a question. False: the user cancelled, the emulator stays (D-8)
    bool confirmUnsavedMedia();

    // Bind audio callback to emulator (audio device runs continuously)
    void bindEmulatorAudio(std::shared_ptr<Emulator> emulator);

    /// @brief Adopt an emulator as the active emulator for this window.
    /// This is the SINGLE point of emulator binding. All emulator adoption
    /// (UI-triggered, automation-triggered, or selection-changed) must go through here.
    /// Handles: binding, audio, screen, debugger, menu, and UI state.
    /// @param emulator The emulator to adopt
    /// @param origin CreatedByGui when this window created the instance - only
    ///        then are the user's saved sound preferences applied; an instance
    ///        created through automation keeps its own values (Adopted)
    void adoptEmulator(std::shared_ptr<Emulator> emulator, EmulatorOrigin origin);

    /// @brief Unbind from the currently adopted emulator without destroying it.
    /// Used when switching to a different emulator - old emulator keeps running headless.
    void unbindFromEmulator();

    /// @brief Release and destroy the currently adopted emulator.
    /// This is the SINGLE point of emulator destruction. Use for stop, destroy, or close.
    /// Handles: unbinding, audio cleanup, screen detach, debugger reset, UI state, and emulator destruction.
    void releaseEmulator();

    // Platform-specific initialization methods
    void initializePlatformMacOS();
    void initializePlatformWindows();
    void initializePlatformLinux();

    // Platform-specific window state handling methods
    void handleWindowStateChangeMacOS(Qt::WindowStates oldState, Qt::WindowStates newState);
    void handleWindowStateChangeWindows(Qt::WindowStates oldState, Qt::WindowStates newState);
    void handleWindowStateChangeLinux(Qt::WindowStates oldState, Qt::WindowStates newState);

    void handleFullScreenShortcutMacOS();
    void handleFullScreenShortcutWindows();
    void handleFullScreenShortcutLinux();

    // region <Mutually Exclusive Top Panels>
    /// Structure representing a top-docked banner widget participating in mutual exclusion.
    /// Only one such panel can be expanded / visible at any time. Opening any panel in this
    /// collection automatically closes all other active panels in the group.
    struct ExclusiveTopPanel
    {
        QWidget* widget = nullptr;
        std::function<bool()> isVisibleByUser;
        std::function<void(bool)> setVisibleByUser;
    };

    /// Register a panel in the mutually exclusive top banners collection.
    void registerExclusiveTopPanel(QWidget* widget,
                                   std::function<bool()> isVisibleByUser,
                                   std::function<void(bool)> setVisibleByUser);

    /// Helper to register a panel and automatically connect its visibilityChanged(bool) signal.
    template <typename TPanel>
    void registerExclusiveTopPanelHelper(TPanel* panel)
    {
        if (!panel)
            return;

        registerExclusiveTopPanel(panel,
            [panel]() { return panel->isVisibleByUser(); },
            [panel](bool visible) { panel->setVisibleByUser(visible); }
        );

        connect(panel, &TPanel::visibilityChanged, this, [this, panel](bool visible) {
            if (visible)
            {
                closeOtherExclusiveTopPanels(panel);
            }
        });
    }

    /// Close all mutually exclusive top panels except the specified one.
    void closeOtherExclusiveTopPanels(QWidget* exceptWidget = nullptr);
    // endregion </Mutually Exclusive Top Panels>

private:
    Ui::MainWindow* ui = nullptr;
    DebuggerWindow* debuggerWindow = nullptr;
    LogWindow* logWindow = nullptr;
    TapeManagerWindow* tapeManagerWindow = nullptr;
    MediaPanelWindow* mediaPanelWindow = nullptr;
    SurfaceTargets* _surfaceTargets = nullptr;           // this window as a view of TargetState (Stream Deck targeting)
    HostControllers* _hostControllers = nullptr;        // host game controllers: service, profiles, player connectors
    ControllersDialog* _controllersDialog = nullptr;    // Tools -> Controllers
    ControllerToast* _controllerToast = nullptr;        // the auto-profile toast (port reads)
    std::unique_ptr<guicontrol::Host> _guiHost;          // the GUI control plane's host (startGuiControl)
    std::unique_ptr<GuiActions> _guiActions;            // the GUI host actions in the core registry; device events
    NetworkWindow* networkWindow = nullptr;
    NextLayersWindow* _nextLayersWindow = nullptr;          // View -> Next Layers (per-layer capture view)
    class WindowRecorder* _windowRecorder = nullptr;      // the window recording (WindowView), made on first use
    HandheldPad* _handheldPad = nullptr;                   // handheld mode only: the pads as the UI reads them
    std::shared_ptr<std::atomic<bool>> _handheldPadAlive;  // the input tap's posts find the window gone
    HandheldMenu* _handheldMenu = nullptr;                 // handheld mode only: the controller menu (handheld.menu)
    OsdKeyboardWindow* _osdKeyboardWindow = nullptr;        // View -> On-screen Keyboard, unrealqt.osd_keyboard
    SlotsWindow* _slotsWindow = nullptr;                   // Machine -> Slots (ZX-bus slots)
    MidiActivityWindow* _midiActivityWindow = nullptr;     // Tools -> MIDI Activity
    SlotChangeController* _slotChangeController = nullptr;   // plan, confirm, restart, Undo (every slot change)
    TrafficWindow* trafficWindow = nullptr;
    Ft812DebugWindow* _ft812DebugWindow = nullptr;  // Debug -> FT812 Debug (VDAC2 machines only)
    DeviceScreenWrapper* _screenWrapper = nullptr;
    HudOverlayWrapper* _hudWrapper = nullptr;
    std::shared_ptr<HudModel> _hudModel;
    bool _autostartDisks = true;      // TR-DOS disk autostart on open (persisted in settings)
    std::string _nextEmulatorModel;   // Model for the next auto-started emulator (empty = default); consumed once
    uint32_t _nextEmulatorRamKb = 128;  // Its RAM size in KB; reset with the model
    std::string _pickedModel;         // Machine chosen in the Machine menu while none runs (empty = default); stays until changed
    uint32_t _pickedRamKb = 128;      // Its RAM size in KB
    bool _hudOverlayVisible = false;  // Session-only HUD visibility state (default off)
    QMutex lockMutex;
    QMutex _audioMutex;              // Protects audio operations from race conditions
    bool _audioInitialized = false;  // Tracks if audio device is initialized
    bool _audioStarted = false;       // Tracks if audio device is started (on-demand)
    std::string _audioBoundId;        // The emulator the host audio was last bound to (a rebind keeps its mute state)

#ifdef ENABLE_AUTOMATION
    Automation* _automation = nullptr;
#endif  // ENABLE_AUTOMATION

    EmulatorManager* _emulatorManager = nullptr;
    EmulatorBinding* m_binding = nullptr;  // Central state binding for UI
    AppSoundManager* _soundManager = nullptr;
    std::shared_ptr<Emulator> _emulator = nullptr;  // TODO: Remove after full binding migration
    /// Where the bound instance came from: the black box runs on the ones this window created
    EmulatorOrigin _emulatorOrigin = EmulatorOrigin::Adopted;
    /// The black box setting on the bound instance (D29): on and created here - it records the last minutes;
    /// off - a black box it runs stops. An explicit recording is never touched
    void applyBlackBox();

    /// Instances the manager announced as destroyed (NC_EMULATOR_INSTANCE_DESTROYED,
    /// recorded on the MessageCenter worker before the instance is released). An
    /// adoption queued before the removal may run after it: adoptEmulator()
    /// refuses these instead of binding the UI to a released instance
    std::mutex _destroyedEmulatorIdsMutex;
    std::unordered_set<std::string> _destroyedEmulatorIds;
    /// Id of the instance the UI finished adopting (guarded by the mutex above).
    /// The destroy notice runs on the MessageCenter worker and reads this, never
    /// _emulator (written by the UI thread); adoptEmulator() commits it under the
    /// same lock it checks the destroyed set with, so a removal racing an
    /// adoption is seen by exactly one side
    std::string _adoptedEmulatorId;
    void setAdoptedEmulatorId(const std::string& id);
    bool isEmulatorGone(const std::shared_ptr<Emulator>& emulator);
    uint32_t _lastFrameCount = 0;
    /// model: a ZX-Poly configuration name or a base model; empty asks. An empty
    /// filePath starts the bare machine
    void startZXPoly(const QString& filePath, const QString& model = QString());
    void releaseZXPolyGroup();
    bool attachScreenToZXPolyDisplay();
    /// The resolved game profile's `video:` section into the screen's smooth motion (mapping-and-profiles.md §7.7)
    void applyGameVideo();
    /// The shown instance's frames handed to the screen again: its [VIDEO] SmoothMotion / EffectsDevice changed (the
    /// automation's smooth_motion, effects_device). A ZX-Poly master's group display has no timed frames: left alone
    void refreshFrameSource();
    /// TimedFrameSource for the shown instance; one the window starts showing takes View > Video Synchronization
    ScreenFrames frameSourceFor(Screen* screen, EmulatorContext* context);
    /// View > Video Synchronization (View/VideoSync, on unless set off); none with UNREAL_QT_VIEW_SETTINGS=off: the
    /// instances keep their [VIDEO] settings
    std::optional<bool> _videoSync;
    std::string _videoSyncApplied;  ///< the instance it went to last
    bool _integerScale = true;           ///< View > Scale > Integer Scaling (View/IntegerScale); carried to every new screen
    bool _gpuWanted = true;              ///< View > GPU Acceleration as asked (View/Gpu); the screen runs it when it can
    QTimer* _gpuRecheckTimer = nullptr;  ///< the GPU asked again a moment after a change (the driver follows late)
    int _gpuRechecksLeft = 0;            ///< more asks while the GPU wanted is not there yet
    void* _sessionNotifyWindow = nullptr;  ///< Windows: the HWND registered for session changes
    QPointer<class VideoSyncWindow> _videoSyncWindow;  ///< Tools > Video Synchronization, made on first use
    bool _switchingModel = false;  // True while model switch is in progress (prevents notification handler interference)

    QPoint _lastCursorPos;
    QPalette _originalPalette;

    bool _inHandler = false;
    bool _initialFitDone = false;  // Window sized to the screen once, on first show
    bool _userResizedWindow = false;  // The user dragged the window size: video mode changes no longer resize it
    bool _refitPending = false;  // A refitWindowToPicture() is queued (scheduleRefit)
    quint64 _windowFitSerial = 0;  // bumped by every window fit: a geometry restore scheduled before it skips
    int _pendingScale = 0;     // View > Scale asked while full screen / maximized: fitted once the normal geometry is back
    static constexpr int kPendingScaleFallbackMs = 1200;  // a platform with no restore timer (macOS' animation)
    void applyPendingScale();
    double _zoomFactor = 2.0;  // Window zoom over the picture's native size, kept across video modes
    int _startScale = 2;       // the zoom of the first fit (View/Scale)
    QTimer* _publishTimer = nullptr;  // coalesces publishWindowDisplay after a burst of changes
    QTimer* _presentWatch = nullptr;  // once a second: publishes when the way to the screen changed (video.present)
    std::string _presentShown;        // that way as last published
    bool _viewSettingsEnabled = true; // UNREAL_QT_VIEW_SETTINGS=off: View/* neither read nor written
    HudThemeId _hudTheme = HudThemeId::DarkGlass;
    QSize _chrome;  // Last sane windowChrome()
    QElapsedTimer _fitClock;  // Time since our last programmatic resize: the window system animates it with resize events of its own
    QSize _fitTarget;  // Window size of our last programmatic resize (tells it from the user's drag)
    DisplayRefreshInfo _displayRefresh;  // Last queried refresh characteristics of our display

    // Stores window geometry before going fullscreen / maximized
    QRect _normalGeometry;
    QRect _maximizedGeometry;
    Qt::WindowStates _preFullScreenState = Qt::WindowNoState;
    bool _isFullScreen = false;
    bool _inTransitionToFullScreen = false;

    // Last directory used for file operations
    QString _lastDirectory;
    QString _lastSaveDirectory;

    DockingManager* _dockingManager = nullptr;
    MenuManager* _menuManager = nullptr;
    ToolBarManager* _toolBarManager = nullptr;
    /// Automation sessions (execution arbiter design §6a): who holds the machine, the GUI locked meanwhile
    class RemoteControlGuard* _remoteControl = nullptr;
    class CompanionController* _companions = nullptr;  ///< companion clients: pairing prompts, the Companions dialog
    class StreamDeckSupervision* _streamDeckSupervision = nullptr;  ///< the Stream Deck daemon, supervised (daemon.md §7)
    class StreamDeckDialog* _streamDeckDialog = nullptr;            ///< Tools > Stream Deck...
    class QShortcut* _fullScreenShortcut = nullptr;
    bool _hudShownForRemoteControl = false;
    QString _remoteControlAnnounced;  // the session the "Remote control" toast was shown for  // the HUD was off and is shown for the session
    TtdWidget* _ttdWidget = nullptr;
    int _lastTtdWidgetHeight = 0;
    bool _adjustingTtdHeight = false;
    StatusBarManager* _statusBarManager = nullptr;

    // Audio settings dialog (singleton, toggled via menu)
    QPointer<AudioSettingsWidget> _audioSettingsWidget;
#ifdef ENABLE_RECORDING
    RecordingWidget* _recordingWidget = nullptr;
    int _lastRecordingWidgetHeight = 0;
    bool _adjustingRecordingHeight = false;
    QPointer<VideoRecordingWidget> _videoRecordingWidget;
#endif

    // Collection of top-docked panels participating in mutual exclusion
    std::vector<ExclusiveTopPanel> _exclusiveTopPanels;
    bool _closingOtherPanels = false;
};
