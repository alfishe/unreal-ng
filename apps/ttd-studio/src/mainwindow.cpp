#include "mainwindow.h"

#include "guicontrol/host.h"
#include "guicontrol/windowbinding.h"
#include "model/session.h"
#include "model/thumbnails.h"
#include "net/connection.h"
#include "widgets/panels.h"
#include "widgets/theme.h"
#include "widgets/timelineview.h"
#include "widgets/transportbar.h"

#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStyleHints>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>

namespace studio
{

MainWindow::MainWindow(const StudioOptions& options, QWidget* parent) : QMainWindow(parent)
{
    const QString savedTheme = QSettings().value(QStringLiteral("theme"), QStringLiteral("system")).toString();
    theme::ApplyTheme(theme::ModeOf(options.theme.isEmpty() ? savedTheme : options.theme));
    theme::LoadFonts();
    setWindowTitle(QStringLiteral("TTD Studio"));

    _connection = new StudioConnection(this);
    _session = new Session(*_connection, this);
    _session->SetPreferredInstance(options.instance);

    auto* central = new QWidget(this);
    auto* column = new QVBoxLayout(central);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    auto* header = new HeaderStrip(*_session, *_connection, central);
    connect(header, &HeaderStrip::themeRequested, this, [this](theme::Mode mode) { SetThemeMode(static_cast<int>(mode)); });
    column->addWidget(header);

    _thumbnails = new Thumbnails(*_session, *_connection, this);
    _timeline = new TimelineView(*_session, _thumbnails);
    auto* monitors = new QSplitter(Qt::Horizontal);
    monitors->setHandleWidth(1);
    monitors->addWidget(new Monitor(*_session));
    monitors->addWidget(new Inspector(*_session));
    monitors->setStretchFactor(0, 3);
    monitors->setStretchFactor(1, 2);
    // Neither side drags away to nothing: the inspector folds with its own tab instead
    monitors->setCollapsible(0, false);
    monitors->setCollapsible(1, false);

    auto* upper = new QWidget;
    auto* upperColumn = new QVBoxLayout(upper);
    upperColumn->setContentsMargins(0, 0, 0, 0);
    upperColumn->setSpacing(0);
    upperColumn->addWidget(monitors, 1);
    upperColumn->addWidget(new TransportBar(*_session, *_timeline));

    auto* rows = new QSplitter(Qt::Vertical);
    rows->setHandleWidth(1);
    rows->addWidget(upper);
    rows->addWidget(_timeline);
    rows->setStretchFactor(0, 3);
    rows->setStretchFactor(1, 2);
    _splitters[0] = rows;
    _splitters[1] = monitors;
    column->addWidget(rows, 1);
    column->addWidget(new StatusLine(*_session, *_connection, central));
    setCentralWidget(central);
    resize(1600, 1000);

    Restyle();
    // System mode follows the OS switching light / dark while the studio runs
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (theme::CurrentMode() != theme::Mode::System)
            return;
        theme::ApplyTheme(theme::Mode::System);
        Restyle();
    });

    AddShortcuts();
    if (options.guiControl)
        StartGuiControl(options.url);
    _connection->Start(options.url);
}

MainWindow::~MainWindow() = default;

void MainWindow::SetThemeMode(int mode)
{
    const auto value = static_cast<theme::Mode>(mode);
    QSettings().setValue(QStringLiteral("theme"), theme::ModeName(value));
    theme::ApplyTheme(value);
    Restyle();
}

void MainWindow::Restyle()
{
    QPalette palette = this->palette();
    palette.setColor(QPalette::Window, theme::kCanvas);
    palette.setColor(QPalette::ToolTipBase, theme::kPanel2);
    palette.setColor(QPalette::ToolTipText, theme::kText);
    // The stock parts (the ruler's menu): the studio's tokens, the same on every platform
    palette.setColor(QPalette::WindowText, theme::kText);
    palette.setColor(QPalette::Base, theme::kPanel2);
    palette.setColor(QPalette::Text, theme::kText);
    palette.setColor(QPalette::Button, theme::kButton);
    palette.setColor(QPalette::ButtonText, theme::kText);
    palette.setColor(QPalette::Highlight, theme::kAccent);
    palette.setColor(QPalette::HighlightedText, theme::kOnAccent);
    palette.setColor(QPalette::Disabled, QPalette::Text, theme::kDim2);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, theme::kDim2);
    QApplication::setPalette(palette);
    setPalette(palette);
    QToolTip::setPalette(palette);
    QToolTip::setFont(theme::Ui(12));
    const QString handle = QStringLiteral("QSplitter::handle { background: %1; }").arg(theme::kLine.name());
    for (QWidget* splitter : _splitters)
        if (splitter != nullptr)
            splitter->setStyleSheet(handle);
    for (QWidget* widget : findChildren<QWidget*>())
        widget->update();
    update();
}

void MainWindow::AddShortcuts()
{
    auto bind = [this](const QKeySequence& key, auto action) {
        auto* shortcut = new QShortcut(key, this);
        shortcut->setContext(Qt::WindowShortcut);
        connect(shortcut, &QShortcut::activated, this, action);
    };
    bind(Qt::Key_Space, [this] { _session->TogglePlay(); });
    bind(Qt::Key_Left, [this] { _session->Step(-1); });
    bind(Qt::Key_Right, [this] { _session->Step(1); });
    bind(QKeySequence(Qt::SHIFT | Qt::Key_Left), [this] { _session->Step(-50); });
    bind(QKeySequence(Qt::SHIFT | Qt::Key_Right), [this] { _session->Step(50); });
    bind(Qt::Key_Home, [this] { _session->ToStart(); });
    bind(Qt::Key_End, [this] { _session->ToEnd(); });
    bind(Qt::Key_K, [this] { _session->SetSpeed(0); });
    // J / L: shuttle backward / forward, each press one step faster (1, 2, 4, 8, 16); the other way slows down first
    bind(Qt::Key_J, [this] {
        const int speed = _session->Speed();
        _session->SetSpeed(speed > 0 ? 0 : (speed == 0 ? -1 : std::max(-16, speed * 2)));
    });
    bind(Qt::Key_L, [this] {
        const int speed = _session->Speed();
        _session->SetSpeed(speed < 0 ? 0 : (speed == 0 ? 1 : std::min(16, speed * 2)));
    });
    bind(Qt::Key_R, [this] { _session->Record(); });
    bind(Qt::Key_M, [this] { _session->ToggleMarkHere(); });
    bind(Qt::Key_F, [this] { _timeline->FitAll(); });
    bind(Qt::Key_Plus, [this] { _timeline->ZoomBy(1.5); });
    bind(Qt::Key_Equal, [this] { _timeline->ZoomBy(1.5); });
    bind(Qt::Key_Minus, [this] { _timeline->ZoomBy(1 / 1.5); });
}

void MainWindow::StartGuiControl(const QString& url)
{
    guicontrol::HostOptions options;
    options.program = QStringLiteral("unreal-ttd-studio");
    options.version = QCoreApplication::applicationVersion();
    options.FromEnvironment();
    // The emulator watched, as its WebAPI base (http://host:port)
    QUrl ws(url);
    const QString endpoint = QStringLiteral("http://%1:%2").arg(ws.host()).arg(ws.port(8090));
    options.endpoints = [endpoint]() { return QJsonArray{endpoint}; };
    _guiHost = std::make_unique<guicontrol::Host>(std::move(options));
    QString error;
    if (!_guiHost->Start(&error))
    {
        qWarning().noquote() << "GUI control: not started:" << error;
        _guiHost.reset();
        return;
    }
    new guicontrol::WindowBinding(*_guiHost, this, QStringLiteral("main"));
}

}  // namespace studio
