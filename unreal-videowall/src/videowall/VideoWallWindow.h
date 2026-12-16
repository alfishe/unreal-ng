#pragma once

#include <QMainWindow>
#include <emulator/video/smoothmotion.h>
#include <QPointer>
#include <QTimer>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <3rdparty/message-center/eventqueue.h>
#include <common/shmhelper.h>
#include <emulator/actions/targetstate.h>

class QMenu;
class Emulator;
class TileGrid;
class TileGridWrapper;
class EmulatorManager;
#ifdef ENABLE_AUTOMATION
class Automation;
#endif
class EmulatorTile;
namespace guicontrol
{
class Host;
}
class AppSoundManager;

/**
 * @brief Main window for the video wall application
 *
 * Manages multiple emulator instances displayed as a grid of tiles.
 * Supports different window modes: full-screen, frameless, windowed.
 */
class VideoWallWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit VideoWallWindow(QWidget* parent = nullptr);
    ~VideoWallWindow() override;

    /// Add a new emulator tile to the grid
    void addEmulatorTile();

    /// Remove an emulator tile from the grid
    void removeEmulatorTile(int index);

    /// Clear all emulator tiles
    void clearAllTiles();

    /// Load a preset configuration
    void loadPreset(const QString& presetName);

    /// Save current configuration as preset
    void savePreset(const QString& presetName);

    /// Toggle frameless window mode (auto-preset)
    void toggleFramelessMode();

    /// Toggle fullscreen mode (auto-preset)
    void toggleFullscreenMode();

    /// Calculate optimal grid layout for screen size
    void calculateAndApplyOptimalLayout(QSize screenSize);

    // Tile management
    void removeLastTile();

    // Window state restoration
    void restoreSavedEmulators();

    // Smart grid resizing (preserves existing tiles)
    void resizeGridIntelligently(QSize screenSize);

    // Async batch creation
    void createEmulatorsAsync(int total);
    void createNextBatch();
    
    // Single Emulator Sync Mode
    void setSingleEmulatorSyncMode(bool enable);

    /// Handle GPU acceleration toggle
    void handleGpuAccelerationToggled(bool enabled);
    /// View > Smooth Motion: the picture between two frames on every tile (the GPU grid; off by default)
    void setSmoothMotion(smoothmotion::Mode mode);

protected:
    void closeEvent(QCloseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    /// Handle tile click for audio binding (toggle)
    void onTileClicked(EmulatorTile* tile);
    /// The same in GPU mode, by the tile's index
    void onGpuTileClicked(int index);

private:
    void setupUI();
    void createMenus();
    void createDefaultPresets();
    void initializeAfterEventLoopStart();

    // Platform-specific shortcut installation (called from createMenus)
    void setupShortcutsWindows();
    void setupShortcutsMacOS();
    void setupShortcutsLinux();

    // Platform-specific fullscreen handlers (called from toggleFullscreenMode)
    void toggleFullscreenWindows();
    void toggleFullscreenMacOS();
    void toggleFullscreenLinux();

    /// Bind audio device to the specified tile's emulator
    void bindAudioToTile(EmulatorTile* tile);

    /// Unbind audio from current tile (mute)
    void unbindAudioFromTile();

    /// Remove the tile whose emulator was destroyed externally (HTTP/CLI);
    /// runs queued on the GUI thread after the pre-free drain window
    void removeTileForDestroyedEmulator(const std::string& emulatorId);

    /// Set sound feature for all tiles (performance optimization)
    void setSoundForAllTiles(bool enabled);

    /// Toggle screen HQ feature for all tiles (Cmd+S)
    void toggleScreenHQForAllTiles();

    /// Toggle fast tape loading feature for all tiles (Ctrl+T)
    void toggleFastTapeForAllTiles();

#ifdef ENABLE_RECORDING
    /// Open Video Wall recording dialog (Cmd+R / Ctrl+R)
    void handleVideoRecordingRequested();
#endif

    // Screenshots: the core Screenshotter (the same picture the WebAPI / MCP / CLI take), per emulator and for the wall
    /// The emulator of the tile with the focus; the only one when there is a single tile; null when it is ambiguous
    std::shared_ptr<Emulator> focusedEmulator() const;
    /// The focused tile's instance as this window's active instance in TargetState (Stream Deck targeting.md: the
    /// video wall is one view; a surface following the focus drives its focused tile)
    void updateSurfaceView();
    /// Copy the focused tile's frame (whole frame, border included) to the clipboard
    void handleTileScreenshotToClipboard();
    /// Save the focused tile's frame to a PNG / GIF file
    void handleTileScreenshotSaveAs();
    /// Save every emulator's frame to a folder, one file per emulator
    void handleAllScreenshotsSave();
    /// Save the wall as it is on the screen (every tile in its place) to a PNG file
    void handleWallScreenshotSaveAs();
    void showScreenshotMessage(const QString& text);

    // Helper methods for GPU/CPU mode abstraction
    int tileCount() const;
    std::vector<std::string> allEmulatorIds() const;
    std::shared_ptr<Emulator> emulatorAt(int index) const;
    /// The tile bound to the sound (a click selects it), -1 none
    int focusedTile() const;
    void setGridFullscreenMode(bool fullscreen);
    void clearGrid();
    void publishStatus() const;

    // UI Components
    TileGrid* _tileGrid = nullptr;  // CPU mode grid (used when _useGPU == false)
    TileGridWrapper* _tileGridWrapper = nullptr;  // Wrapper for GPU mode

    // Emulator management (singleton, not owned)
    EmulatorManager* _emulatorManager = nullptr;

    // Sound manager for audio binding
    AppSoundManager* _soundManager = nullptr;

    // Currently audio-bound tile (only one at a time)
    // Using QPointer to auto-nullify when tile is deleted (CPU mode only)
    QPointer<EmulatorTile> _audioBoundTile;
    int _audioBoundIndex = -1;  // GPU mode: index of audio-bound emulator

    // Observer IDs for reliable lambda removal in the destructor
    // (capturing lambdas cannot be matched by value - see RemoveObserverById)
    actions::ViewHandle _surfaceView;   ///< this window as a view of TargetState
    std::string _surfaceActive;         ///< the active instance last reported
    QTimer* _surfaceTimer = nullptr;    ///< focus paths are many: a cheap check every 200 ms besides the direct calls
    std::uint64_t _instanceCreatedObserverId = 0;
    std::uint64_t _instanceDestroyedObserverId = 0;

    // Audio binding bookkeeping. _audioBoundEmulatorId is read from the
    // MessageCenter worker inside the pre-free drain window and written on
    // the GUI thread - both sides hold _audioBindMutex.
    std::mutex _audioBindMutex;
    std::string _audioBoundEmulatorId;

    // GPU acceleration state
    bool _useGPU = false;
    QAction* _gpuAccelerationAction = nullptr;

    // Smooth motion (the GPU grid's tiles): off unless asked for; UNREAL_SMOOTH_MOTION sets it at start
    smoothmotion::Mode _smoothMode = smoothmotion::Mode::Off;
    QMenu* _smoothMenu = nullptr;
    QTimer* _smoothStateTimer = nullptr;  ///< publishes the tiles' smooth motion state; only while it is on
    void applySmoothMotion();

    // Shared Memory status handle (zero disk I/O publisher)
    mutable ipc::ShmHandle _statusShm;

#ifdef ENABLE_RECORDING
    // Recording widget dialog
    QPointer<QWidget> _recordingWidget;
#endif

#ifdef ENABLE_AUTOMATION
    // Automation system (WebAPI, CLI, Python, Lua) - singleton, not owned
    Automation* _automation = nullptr;
#endif

    // Configuration
    int _currentPresetIndex = -1;

    // Window state
    bool _isFrameless = false;
    bool _isFullscreen = false;

    // Track mode for auto-preset behavior
    enum class WindowMode
    {
        Windowed,   // Manual tile management
        Frameless,  // Auto-preset for frameless
        Fullscreen  // Auto-preset for fullscreen
    };
    WindowMode _windowMode = WindowMode::Windowed;

    // Saved state for restoration when exiting auto-preset modes
    QRect _savedGeometry;
    std::vector<std::string> _savedEmulatorIds;

    // Async batch creation state
    int _pendingEmulators = 0;
    QTimer* _batchTimer = nullptr;
    static constexpr int BATCH_SIZE = 4;
    static constexpr int BATCH_DELAY_MS = 100;

    // Screen HQ toggle state (default: enabled)
    bool _screenHQEnabled = true;

    // Fast tape loading toggle state (default: enabled — mirrors the feature default)
    bool _fastTapeEnabled = true;

    // Single sync mode state
    bool _singleSyncMode = false;

    /// The GUI control plane's host (docs/emulator/design/gui-control): the window `main` and its view `tilegrid`
    /// (focus, single sync, layout); null when it could not listen
    std::unique_ptr<guicontrol::Host> _guiHost;
    void startGuiControl();
    /// The tilegrid view's state (tiles, the focused tile, single sync, layout) to the plane's subscribers
    void publishGuiState() const;

    // Auto-hide menu bar in fullscreen
    QTimer* _menuAutoHideTimer = nullptr;
    static constexpr int MENU_AUTO_HIDE_DELAY_MS = 2000;
    static constexpr int MENU_TRIGGER_ZONE_HEIGHT = 10;  // pixels from top

};
