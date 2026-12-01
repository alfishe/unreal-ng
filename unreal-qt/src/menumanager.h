#pragma once

#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QMenuBar>
#include <QObject>
#include <memory>
#include <vector>

class Emulator;
class MainWindow;
struct TMemModel;

#include "3rdparty/message-center/messagecenter.h"

/// @brief MenuManager - Manages all menu-related functionality for the main window
///
/// This class creates and manages a comprehensive cross-platform menu system that provides
/// shortcuts to all emulator control functions.
class MenuManager : public QObject, public Observer
{
    Q_OBJECT

public:
    explicit MenuManager(MainWindow* mainWindow, QMenuBar* menuBar, QObject* parent = nullptr);
    virtual ~MenuManager();

    /// Machine > Controllers: empty until it opens (the owner fills it on aboutToShow)
    QMenu* machineControllersMenu() const
    {
        return _machineControllersMenu;
    }
    /// Machine > Transfer State To: empty until it opens (the owner fills it on aboutToShow, StateTransferChoices::Fill)
    QMenu* machineTransferMenu() const
    {
        return _machineTransferMenu;
    }

    // Update menu states based on active emulator
    // Queries emulator directly - no state duplication!
    void updateMenuStates(std::shared_ptr<Emulator> activeEmulator);
    /// The TURBO Switch item follows the machine (CLI / WebAPI / TTD replay flip it too)
    void updateFrontPanelSwitches(const std::shared_ptr<Emulator>& activeEmulator);
    /// File > Save Snapshot: each format's item enabled when the machine can be saved in it now, the reason as its tip
    void updateSaveSnapshotMenu(const std::shared_ptr<Emulator>& activeEmulator);

    // Update machine model selection based on active emulator's model
    void updateMachineModelSelection(std::shared_ptr<Emulator> activeEmulator);
    /// The "MODEL:RAM" entry now checked (a pick made while no machine runs)
    void setCurrentModelKey(const QString& key) { _currentModelShortName = key; }

    // Set the current active emulator instance
    void setActiveEmulator(std::shared_ptr<Emulator> emulator);

    // Reset viewport selection to default (Full Overscan)
    void resetViewportSelection();
    // Check the picture view shown (0 full, 1 screen, 2 content) without emitting pictureViewChanged
    void setPictureViewSelection(int mode);

    // Check the viewport preset shown (0 full, 1 symmetric, 2 standard, 3 screen only) without emitting viewportChanged
    void setViewportSelection(int presetIndex);

    // Sync the Tape Manager check state from the window's own close box
    // (setChecked does not re-emit triggered)
    void setTapeManagerChecked(bool checked);
    void setMediaPanelChecked(bool checked);
    /// The route as set ("AUTO" .. "BOTH"), the route in force, and whether a PS/2 controller is fitted
    void setHostKeyboardRoute(const QString& route, const QString& effective, bool ps2Controller,
                              const QString& controller = QString());
    /// Machine > Host Keyboard > Pass Command as Win Key (macOS only; a no-op elsewhere)
    void setCommandKeyToGuestChecked(bool checked);
    void setNetworkWindowChecked(bool checked);
    void setSlotsWindowChecked(bool checked);
    void setNextLayersChecked(bool checked);
    void setOsdKeyboardChecked(bool checked);
    void setMidiActivityChecked(bool checked);
    void setTrafficWindowChecked(bool checked);
    void setFt812DebugChecked(bool checked);

    // Sync the Debug -> Debugger -> Embedded check state from the window's own show / hide
    // (setChecked does not re-emit triggered)
    void setDebuggerChecked(bool checked);

    // Sync the View -> Toolbar / Status Bar / HUD check state (setChecked does not re-emit triggered)
    void setToolBarChecked(bool checked);
    void setStatusBarChecked(bool checked);
    void setHudOverlayChecked(bool checked);
    void setIntegerScaleChecked(bool checked);  // View -> Scale -> Integer Scaling
    /// Reflect the persisted "Autostart disks" preference in the Machine menu
    void setAutostartDisksChecked(bool checked);
    void setGpuAccelerationChecked(bool checked);
    void setGpuAccelerationAvailable(bool available);
    /// View > Renderer: checks `wanted` ("gl" / "vulkan") without emitting rendererChanged; Vulkan enabled when
    /// offered; the submenu shown only in a build with Vulkan
    void setRenderer(const QString& wanted, bool vulkanOffered, bool vulkanBuilt);
    void setCrtEffectsChecked(bool checked);
    void setCrtEffectsEnabled(bool enabled);
    void setCrtProfile(int profileIndex);
    /// Check the custom shader's entry
    void setCrtShader(const QString& name);
    /// Custom shaders need the GPU: their entries are greyed out without it
    void setCustomShadersEnabled(bool enabled);
    void populateCrtProfileMenu();
    void setTemporalBlendingChecked(bool checked);
    void setVideoSyncChecked(bool checked);
    void setTemporalBlendingEnabled(bool enabled);

    // Actions shared with the transport toolbar (ToolBarManager). Their visible /
    // enabled / checked state is maintained by updateMenuStates()
    QAction* fullScreenAction() const { return _fullScreenAction; }
    QAction* companionsAction() const { return _companionsAction; }
    QAction* streamDeckAction() const { return _streamDeckAction; }
    QAction* videoSyncWindowAction() const { return _videoSyncWindowAction; }
    QAction* overscanAction() const { return _overscanAction; }  // Pentagon only (hidden otherwise)
    QAction* mediaPanelAction() const { return _mediaPanelAction; }
    QMenu* viewMenu() const { return _viewMenu; }
    QMenu* runMenu() const { return _runMenu; }
    QAction* exitAction() const { return _exitAction; }
#ifdef ENABLE_RECORDING
    QAction* videoRecordingAction() const { return _videoRecordingAction; }
    QAction* videoRecordingDialogAction() const { return _videoRecordingDialogAction; }
#endif

    // Observer callback for emulator state changes
    void handleEmulatorStateChanged(int id, Message* message);
    void handleEmulatorInstanceCreated(int id, Message* message);
    void handleFDDDiskChanged(int id, Message* message);
    /// NC_FEATURE_CHANGED / NC_SPEED_CHANGED: TTD recording start/stop and speed changes
    void handleSpeedOrFeatureChanged(int id, Message* message);
#ifdef ENABLE_RECORDING
    void handleRecordingStateChanged(int id, Message* message);
#endif

signals:
    /// Debug > Time Travel: the black box switched on or off, its window changed (saved in the settings already)
    void blackBoxToggled(bool on);
    void blackBoxMinutesChanged(int minutes);

    // Signal emitted when user requests to open a file
    void openFileRequested();
    /// File > Recent Files: one of the files opened lately (RecentFiles)
    void openRecentFileRequested(const QString& path);
    void openSnapshotRequested();
    void openTapeRequested();
    void openDiskRequested();
    void insertMediumRequested();
    void openZXPolyRequested();  // ZX-Poly: four synchronized instances (.zxp / multiloader disk)
    void importAudioTapeRequested();  // tape-audio-bridge §7.3: WAV/FLAC/MP3 → .tzx/.tap
    void stopRzxRequested();          // stop RZX playback, the machine runs live
    /// Save a snapshot; `extension` = "szx" / "z80" / "sna" for that format's dialog, empty for the dialog of every format
    /// the machine can be saved in now
    void saveSnapshotRequested(const QString& extension);
    
    // Disk save signals
    void saveDiskRequested();       // Save to original path
    void saveDiskAsTRDRequested();  // Save As TRD
    void saveDiskAsSCLRequested();  // Save As SCL
    void saveDiskAsUDIRequested();  // Save As UDI (lossless)

    // Emulator control signals
    void startRequested();
    void pauseRequested();
    void resumeRequested();
    void resetRequested();
    void hardResetRequested();  // Power cycle (Emulator::Reset(true))
    void stopRequested();

    // Machine control signals
    void fastDiskToggled(bool enabled);
    void autostartDisksToggled(bool enabled);
    void contentionToggled(bool enabled);
    void lowLatencyToggled(bool enabled);
    /// Machine > TURBO Switch: the Profi front-panel switch
    void frontPanelTurboToggled(bool on);
    /// Machine > CP/M Switch: the Profi v5 front-panel switch
    void frontPanelCpmToggled(bool on);
    /// Machine > Host Keyboard: "auto" | "matrix" | "ps2" | "both"
    void hostKeyboardRouteRequested(const QString& route);
    /// Machine > Host Keyboard > Pass Command as Win Key (macOS)
    void commandKeyToGuestToggled(bool on);
    /// The Machine menu opens: the owner refreshes the route check marks
    void machineMenuAboutToShow();

    // Speed control signals
    void speedMultiplierChanged(int multiplier);
    void turboModeToggled(bool enabled);

    // Debug signals
    void stepInRequested();
    void stepOverRequested();
    void stepOutRequested();
    void runToCursorRequested();
    void toggleBreakpointRequested();     ///< at the disassembly cursor with the debugger shown, else at PC
    void clearAllBreakpointsRequested();  ///< the user's breakpoints (owned ones stay)
    void showBreakpointsRequested();
    void showRegistersRequested();
    void showMemoryRequested();

    // View signals
    void toolBarToggled(bool visible);
    void statusBarToggled(bool visible);
    void hudOverlayToggled(bool visible);
    void gpuAccelerationToggled(bool enabled);
    /// View > Renderer: "gl" / "vulkan"
    void rendererChanged(const QString& renderer);
    void crtEffectsToggled(bool enabled);
    void crtProfileChanged(int profileIndex);
    void crtShaderChanged(const QString& name);  ///< a custom shader (GPU only)
    void temporalBlendingToggled(bool enabled);
    void videoSyncToggled(bool on);              // View -> Video Synchronization
    void videoSyncWindowRequested();             // Tools -> Video Synchronization...
    void debuggerToggled(bool visible);
    /// Debug > Debugger > eCat / Unreal TUI / Unreal TUI, TS-Conf: start that program (externaldebuggers.h) over this window's emulator
    void externalDebuggerRequested(const QString& program);
    void logWindowToggled(bool visible);
    void tapeManagerToggled(bool visible);
    void mediaPanelToggled(bool visible);
    void networkWindowToggled(bool visible);
    void slotsWindowToggled(bool visible);      // Machine -> Slots (ZX-bus slots)
    void osdKeyboardToggled(bool visible);      // View -> On-screen Keyboard (the machine's own keyboard)
    void nextLayersToggled(bool visible);       // View -> Next Layers (per-layer capture view)
    void midiActivityToggled(bool visible);     // Tools -> MIDI Activity
    void trafficWindowToggled(bool visible);
    void ft812DebugToggled(bool visible);
    void fullScreenToggled();
    void scaleRequested(int scale);  // View -> Scale -> Nx
    void integerScaleToggled(bool on);  // View -> Scale -> Integer Scaling
    void overscanModeToggled(bool enabled);
    void viewportChanged(int presetIndex);
    /// View > Picture: 0 full, 1 screen, 2 content (PictureView::Mode)
    void pictureViewChanged(int mode);

    // Machine signals
    void machineModelChangeRequested(const QString& modelShortName);
    /// The running machine's configuration changed ("ATM-Turbo 2+ v7.10 512K"; empty: no machine)
    void currentMachineChanged(const QString& title);
    void zxpolyConfigurationRequested(const QString& configurationName);  // Machine -> ZXPoly-48k / 128k / Pentagon
    void tapeTrapsToggled(bool enabled);
    void turboTapeToggled(bool enabled);
    void mniRequested();  // Machine -> MNI: NMI + service monitor (plain NMI on other models)

    // Tools signals
    void intParametersRequested();
    void audioSettingsRequested();
    void temporalEffectsRequested();
    void hudSettingsRequested();
    void controllersRequested();  ///< Tools > Controllers...: host game controllers, connectors, bindings
    void companionsRequested();  ///< Tools > Companions...: paired companion clients, revoke
    void streamDeckRequested();  ///< Tools > Stream Deck...: the daemon's supervision, pairing, decks
    void screenshotRequested();
    void saveScreenshotRequested();
#ifdef ENABLE_RECORDING
    void videoRecordingRequested();
    void videoRecordingDialogRequested();  ///< Tools > Video Recording...: the full recording dialog
    void quickRecordRequested(const QString& presetName);
    void recordingStateChanged(bool isRecording);
#endif

private:
    void createFileMenu();
    void createEditMenu();
    void createViewMenu();
    void createRunMenu();
    void createMachineMenu();
    void createDebugMenu();
    void createToolsMenu();
    void createHelpMenu();

    // Platform-specific menu adjustments
    void applyPlatformSpecificSettings();

private:
    MainWindow* _mainWindow;
    QMenuBar* _menuBar;
    std::weak_ptr<Emulator> _activeEmulator;  // Weak reference - don't own the emulator

    // Menus
    QMenu* _fileMenu;
    QMenu* _editMenu;
    QMenu* _viewMenu;
    QMenu* _runMenu;
    QMenu* _machineMenu;
    QMenu* _debugMenu;
    QMenu* _toolsMenu;
    QMenu* _helpMenu;

    // File Menu Actions
    QAction* _openAction;
    QAction* _openSnapshotAction;
    QAction* _openTapeAction;
    QAction* _openDiskAction;
    QAction* _insertMediumAction;
    QAction* _openZXPolyAction;
    QAction* _importAudioTapeAction;
    QAction* _stopRzxAction = nullptr;  ///< enabled while an RZX recording plays
    QMenu* _saveSnapshotMenu;
    QAction* _saveSnapshotAction = nullptr;      ///< any available format (Ctrl+S)
    QAction* _saveSnapshotSZXAction = nullptr;
    QAction* _saveSnapshotSNAAction = nullptr;
    QAction* _saveSnapshotZ80Action = nullptr;
    QMenu* _saveDiskMenu;
    QAction* _saveDiskAction;       // Save (to original path)
    QAction* _saveDiskTRDAction;    // Save as TRD
    QAction* _saveDiskSCLAction;    // Save as SCL
    QAction* _saveDiskUDIAction;    // Save as UDI
    QMenu* _recentFilesMenu = nullptr;  ///< File > Recent Files: the core's RecentFiles, built when it opens
    QAction* _exitAction;

    // Edit Menu Actions
    QAction* _preferencesAction;

    // View Menu Actions
    QAction* _toolBarAction;
    QAction* _statusBarAction;
    QAction* _hudOverlayAction = nullptr;
    QAction* _gpuAccelerationAction = nullptr;
    QMenu* _rendererMenu = nullptr;
    QAction* _rendererGlAction = nullptr;
    QAction* _rendererVulkanAction = nullptr;
    QAction* _crtEffectsAction = nullptr;
    QMenu* _crtProfileMenu = nullptr;
    QActionGroup* _crtProfileGroup = nullptr;
    QAction* _temporalBlendingAction = nullptr;
    QAction* _videoSyncAction = nullptr;
    QAction* _videoSyncWindowAction = nullptr;
    QAction* _debuggerAction;
    QAction* _tuiTsConfDebuggerAction = nullptr;  // Debug > Debugger > Unreal TUI, TS-Conf: only on a TS-Conf machine
    QAction* _logWindowAction;
    QAction* _tapeManagerAction;
    QAction* _mediaPanelAction = nullptr;
    QAction* _controllersAction = nullptr;
    QAction* _networkWindowAction = nullptr;
    QAction* _slotsWindowAction = nullptr;
    QMenu* _machineControllersMenu = nullptr;
    QMenu* _machineTransferMenu = nullptr;
    QAction* _nextLayersAction = nullptr;
    QAction* _osdKeyboardAction = nullptr;
    QAction* _midiActivityAction = nullptr;
    QAction* _trafficWindowAction = nullptr;
    QAction* _ft812DebugAction = nullptr;  // Debug -> FT812 Debug: only while the machine has the VDAC2 card
    QAction* _fullScreenAction;
    QMenu* _scaleMenu = nullptr;
    std::vector<QAction*> _scaleActions;
    QAction* _integerScaleAction = nullptr;

    // Overscan Menu Actions (Pentagon only)
    QAction* _overscanAction;
    QMenu* _viewportMenu;
    QActionGroup* _viewportGroup;
    QAction* _viewportFullOverscanAction;
    QAction* _viewportSymmetricAction;
    QAction* _viewportStandardAction;
    QAction* _viewportScreenOnlyAction;
    QActionGroup* _pictureViewGroup = nullptr;
    QAction* _pictureViewActions[3] = {nullptr, nullptr, nullptr};

    // Run Menu Actions
    QAction* _startAction;
    QAction* _pauseAction;
    QAction* _resumeAction;
    QAction* _stopAction;
    QAction* _resetAction;
    QAction* _hardResetAction;
    QMenu* _speedMenu;
    QActionGroup* _speedGroup;
    QAction* _speed1xAction;
    QAction* _speed2xAction;
    QAction* _speed4xAction;
    QAction* _speed8xAction;
    QAction* _speed16xAction;
    QAction* _turboModeAction;

    // Machine Menu Actions
    QActionGroup* _machineModelGroup;
    std::vector<QAction*> _machineModelActions;
    std::vector<QAction*> _zxpolyConfigurationActions;  // data: the configuration name (ZXPolyGroup::Configurations)
    std::vector<QAction*> _machineVariantActions;  // machine variants (MachineVariants): TS-Conf + VDAC2
    std::vector<QMenu*> _machineFamilyMenus;       // a submenu per machine family (MachineCatalog), bold when current
    QString _currentModelShortName;
    QAction* _currentMachineAction = nullptr;  ///< read-only first entry of the Machine menu: the running configuration
    QString _currentMachineTitle;
    QAction* _tapeTrapsAction;
    QAction* _mniAction;
    QAction* _turboTapeAction;
    QAction* _fastDiskAction = nullptr;
    QAction* _autostartDisksAction = nullptr;
    QAction* _contentionAction = nullptr;
    QAction* _lowLatencyAction = nullptr;  ///< mirrors the feature lowlatency of the active machine
    QAction* _frontPanelTurboAction = nullptr;
    QAction* _frontPanelCpmAction = nullptr;
    QMenu* _hostKeyboardMenu = nullptr;
    QActionGroup* _hostKeyboardGroup = nullptr;
    QAction* _commandKeyToGuestAction = nullptr;

    // Debug Menu Actions
    QAction* _stepInAction;
    QAction* _stepOverAction;
    QAction* _stepOutAction;
    QAction* _runToCursorAction;
    QAction* _toggleBreakpointAction;
    QAction* _clearAllBreakpointsAction;
    QAction* _showBreakpointsAction;
    QAction* _showRegistersAction;
    QAction* _showMemoryAction;
    QAction* _blackBoxAction = nullptr;    // Debug > Time Travel > Always Record (Black Box)
    QMenu* _blackBoxMinutesMenu = nullptr; // Debug > Time Travel > Keep Last

    // Tools Menu Actions
    QAction* _settingsAction;
    QAction* _intParametersAction;
    QAction* _audioSettingsAction;
    QAction* _temporalEffectsAction = nullptr;
    QAction* _hudSettingsAction;
    QAction* _companionsAction = nullptr;
    QAction* _streamDeckAction = nullptr;
    QAction* _screenshotAction;
    QAction* _saveScreenshotAction;
#ifdef ENABLE_RECORDING
    QAction* _videoRecordingAction;
    QAction* _videoRecordingDialogAction = nullptr;

    // Quick Record submenu
    QMenu* _quickRecordMenu = nullptr;
#endif

    // Help Menu Actions
    QAction* _aboutAction;
    QAction* _documentationAction;
    QAction* _keyboardShortcutsAction;
};
