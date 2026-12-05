// The studio's one window: the header strip, the Program monitor beside the inspector, the transport, the timeline,
// the status line. Owns the connection and the session; hosts the GUI control plane (window `main`).
#pragma once

#include <QMainWindow>

#include <memory>

namespace guicontrol
{
class Host;
}

namespace studio
{

class HudOverlay;
class Session;
class Thumbnails;
class Activity;
class CauseChain;
class FindBar;
class FindPanel;
class Finder;
class MemoryMap;
class Watches;
class StudioConnection;
class TimelineView;
class TimelineScrollBar;

struct StudioOptions
{
    QString url = QStringLiteral("ws://127.0.0.1:8090/api/v1/ws");
    QString instance;
    QString theme;  // "system" / "light" / "dark"; empty: the saved choice (system the first time)
    bool guiControl = true;
};

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(const StudioOptions& options, QWidget* parent = nullptr);
    ~MainWindow() override;

    [[nodiscard]] Session& GetSession()
    {
        return *_session;
    }
    /// The keyboard and mouse card (? / F1)
    [[nodiscard]] Thumbnails& GetThumbnails()
    {
        return *_thumbnails;
    }
    /// The phases and counters of the timeline's blocks
    [[nodiscard]] Activity& GetActivity()
    {
        return *_activity;
    }
    /// Find and Why (README §7.2, 7.3)
    [[nodiscard]] Finder& GetFinder()
    {
        return *_finder;
    }
    [[nodiscard]] CauseChain& GetCauseChain()
    {
        return *_why;
    }
    /// The watch list and its values (README §7.4)
    [[nodiscard]] Watches& GetWatches()
    {
        return *_watches;
    }
    [[nodiscard]] HudOverlay& Hud()
    {
        return *_hud;
    }

private:
    void AddShortcuts();
    void StartGuiControl(const QString& url);
    /// Switches the theme from the header strip, remembering the choice
    void SetThemeMode(int mode);
    /// Repaints everything in the tokens now in use (after a theme or a system scheme change)
    void Restyle();
    /// The timeline row of the splitter as tall as the timeline wants, within 60% of the column
    void FitTimelineHeight();

    StudioConnection* _connection = nullptr;
    Session* _session = nullptr;
    TimelineView* _timeline = nullptr;
    TimelineScrollBar* _timelineScroll = nullptr;
    Thumbnails* _thumbnails = nullptr;
    Activity* _activity = nullptr;
    MemoryMap* _memoryMap = nullptr;
    Finder* _finder = nullptr;
    CauseChain* _why = nullptr;
    Watches* _watches = nullptr;
    FindBar* _findBar = nullptr;
    FindPanel* _findPanel = nullptr;
    bool _findOpen = false;  // a search or a chain was open at the last change
    HudOverlay* _hud = nullptr;
    QWidget* _splitters[2] = {nullptr, nullptr};
    bool _timelineSized = false;  // the person dragged the timeline's height
    bool _timelineSizedExpanded = false;
    bool _timelineFitOnce = false;
    QWidget* _transport = nullptr;
    static constexpr int kSplitterHandle = 5;
    /// The settings key of the lower part's height the person dragged, per collapsed / expanded timeline
    static QString LowerHeightKey(bool expanded)
    {
        return expanded ? QStringLiteral("layout/lowerHeight/expanded") : QStringLiteral("layout/lowerHeight/collapsed");
    }
    std::unique_ptr<guicontrol::Host> _guiHost;
};

}  // namespace studio
