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
class StudioConnection;
class TimelineView;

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

    StudioConnection* _connection = nullptr;
    Session* _session = nullptr;
    TimelineView* _timeline = nullptr;
    Thumbnails* _thumbnails = nullptr;
    HudOverlay* _hud = nullptr;
    QWidget* _splitters[2] = {nullptr, nullptr};
    std::unique_ptr<guicontrol::Host> _guiHost;
};

}  // namespace studio
