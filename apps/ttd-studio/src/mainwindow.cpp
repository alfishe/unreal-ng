#include "mainwindow.h"

#include "guicontrol/host.h"
#include "guicontrol/windowbinding.h"
#include "model/session.h"
#include "model/activity.h"
#include "model/causechain.h"
#include "model/finder.h"
#include "model/memorymap.h"
#include "model/thumbnails.h"
#include "model/watches.h"
#include "net/connection.h"
#include "widgets/findbar.h"
#include "widgets/findpanel.h"
#include "widgets/hudoverlay.h"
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
#include <QTimer>
#include <QStyleHints>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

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
    connect(header, &HeaderStrip::helpRequested, this, [this] { _hud->Toggle(); });
    column->addWidget(header);

    _thumbnails = new Thumbnails(*_session, *_connection, this);
    _activity = new Activity(*_session, *_connection, this);
    _timeline = new TimelineView(*_session, _thumbnails, _activity);
    _memoryMap = new MemoryMap(*_session, *_connection, this);
    _timeline->SetMemoryMap(_memoryMap);
    _finder = new Finder(*_session, *_connection, this);
    _why = new CauseChain(*_session, *_connection, this);
    _timeline->SetFind(_finder, _why);
    _watches = new Watches(*_session, *_connection, this);
    _timeline->SetWatches(_watches);
    auto* monitors = new QSplitter(Qt::Horizontal);
    monitors->setHandleWidth(kSplitterHandle);
    monitors->addWidget(new Monitor(*_session));
    auto* inspector = new Inspector(*_session);
    monitors->addWidget(inspector);
    connect(inspector, &Inspector::branchMenuRequested, this,
            [this](int branchId, const QPoint& global) { _timeline->BranchMenu(global, branchId); });
    // Found and Why: beside the inspector while a search or a chain is open
    _findPanel = new FindPanel(*_finder, *_why);
    connect(_findPanel, &FindPanel::watchRequested, this, [this](const QString& address) { _timeline->EditWatch(-1, address); });
    _findPanel->hide();
    monitors->addWidget(_findPanel);
    connect(_findPanel, &FindPanel::contentChanged, this, [this] {
        const bool open = _findPanel->HasContent();
        _findPanel->setVisible(open);
        if (open && !_findOpen)
            _timeline->SetExpanded(true);  // the Find block's rows under the filmstrip
        _findOpen = open;
    });
    monitors->setStretchFactor(0, 3);
    monitors->setStretchFactor(1, 2);
    monitors->setStretchFactor(2, 3);
    // Neither side drags away to nothing: the inspector folds with its own tab instead
    monitors->setCollapsible(0, false);
    monitors->setCollapsible(1, false);
    monitors->setCollapsible(2, false);

    auto* upper = new QWidget;
    auto* upperColumn = new QVBoxLayout(upper);
    upperColumn->setContentsMargins(0, 0, 0, 0);
    upperColumn->setSpacing(0);
    upperColumn->addWidget(monitors, 1);

    // Two parts the person sizes with the handle between them (owner, 2026-12-04): above the Program monitor and the
    // inspector, below the transport and the timeline. The height dragged is kept (per collapsed / expanded timeline,
    // across runs) and a window resize goes to the upper part
    auto* rows = new QSplitter(Qt::Vertical);
    rows->setHandleWidth(kSplitterHandle);
    rows->setChildrenCollapsible(false);
    rows->addWidget(upper);
    // The transport, the timeline and under it its horizontal scroll bar (shown while the history is wider than the view)
    auto* timelineBox = new QWidget;
    auto* timelineColumn = new QVBoxLayout(timelineBox);
    timelineColumn->setContentsMargins(0, 0, 0, 0);
    timelineColumn->setSpacing(0);
    _transport = new TransportBar(*_session, *_timeline);
    timelineColumn->addWidget(_transport);
    _findBar = new FindBar(*_finder, *_why);
    _findBar->SetLabelSource(_watches);
    timelineColumn->addWidget(_findBar);
    connect(_timeline, &TimelineView::findRequested, this, [this](const FindQuery& query) {
        _findBar->SetQuery(query);
        _findBar->OpenFind();
    });
    connect(_why, &CauseChain::changed, this, [this] {
        if (_why->HasChain())
            _findPanel->ShowWhy();
    });
    connect(_finder, &Finder::changed, this, [this] {
        if (_finder->Busy())
            _findPanel->ShowFound();
    });
    timelineColumn->addWidget(_timeline, 1);
    _timelineScroll = new TimelineScrollBar(*_timeline, timelineBox);
    timelineColumn->addWidget(_timelineScroll);
    rows->addWidget(timelineBox);
    rows->setStretchFactor(0, 1);
    rows->setStretchFactor(1, 0);
    _splitters[0] = rows;
    connect(_timeline, &TimelineView::heightWanted, this, &MainWindow::FitTimelineHeight);
    connect(rows, &QSplitter::splitterMoved, this, [this, rows] {
        _timelineSized = true;
        QSettings().setValue(LowerHeightKey(_timeline->Expanded()), rows->sizes().value(1));
    });
    _splitters[1] = monitors;
    column->addWidget(rows, 1);
    column->addWidget(new StatusLine(*_session, *_connection, central));
    setCentralWidget(central);
    _hud = new HudOverlay(central);
    resize(1600, 1000);
    QTimer::singleShot(0, this, &MainWindow::FitTimelineHeight);  // the remembered split once the window has a size

    Restyle();
    // System mode follows the OS switching light / dark while the studio runs
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (theme::CurrentMode() != theme::Mode::System)
            return;
        theme::ApplyTheme(theme::Mode::System);
        Restyle();
    });

    AddShortcuts();
    // Expanded from the last run: its height once the window has its size
    QTimer::singleShot(0, this, &MainWindow::FitTimelineHeight);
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
    // A handle wide enough to grab, drawn as a line (brighter under the pointer)
    const QString handle = QStringLiteral("QSplitter::handle { background: %1; }"
                                          "QSplitter::handle:vertical { margin: 2px 0px; }"
                                          "QSplitter::handle:horizontal { margin: 0px 2px; }"
                                          "QSplitter::handle:hover { background: %2; }")
                               .arg(theme::kLine.name(), theme::kAccent.name());
    for (QWidget* splitter : _splitters)
        if (splitter != nullptr)
            splitter->setStyleSheet(handle);
    if (_timeline != nullptr)
        _timeline->InvalidateBlocks();  // its blocks' pictures are in the old tokens
    for (QWidget* widget : findChildren<QWidget*>())
        widget->update();
    update();
}

void MainWindow::AddShortcuts()
{
    // One table binds the keys and fills the keyboard card: a key is listed exactly when it does something
    struct Key
    {
        QKeySequence sequence;
        std::function<void()> action;
    };
    QVector<KeyHint> hints;
    auto add = [this, &hints](const QString& group, const QString& what, std::initializer_list<Key> keys) {
        QStringList shown;
        for (const Key& key : keys)
        {
            auto* shortcut = new QShortcut(key.sequence, this);
            shortcut->setContext(Qt::WindowShortcut);
            connect(shortcut, &QShortcut::activated, this, key.action);
            shown << HudOverlay::KeyText(key.sequence);
        }
        hints.append(KeyHint{group, shown.join(QStringLiteral(" / ")), what});
    };
    const QString playback = QStringLiteral("Playback");
    const QString navigate = QStringLiteral("Navigate");
    const QString timeline = QStringLiteral("Timeline");
    add(playback, QStringLiteral("Play / pause"), {{Qt::Key_Space, [this] { _session->TogglePlay(); }}});
    // J / L: shuttle backward / forward, each press one step faster (1, 2, 4, 8, 16); the other way slows down first
    add(playback, QStringLiteral("Play backward, faster each press"), {{Qt::Key_J, [this] {
        const int speed = _session->Speed();
        _session->SetSpeed(speed > 0 ? 0 : (speed == 0 ? -1 : std::max(-16, speed * 2)));
    }}});
    add(playback, QStringLiteral("Play forward, faster each press"), {{Qt::Key_L, [this] {
        const int speed = _session->Speed();
        _session->SetSpeed(speed < 0 ? 0 : (speed == 0 ? 1 : std::min(16, speed * 2)));
    }}});
    add(playback, QStringLiteral("Stop the shuttle"), {{Qt::Key_K, [this] { _session->SetSpeed(0); }}});
    add(playback, QStringLiteral("Record from here"), {{Qt::Key_R, [this] { _session->Record(); }}});
    add(navigate, QStringLiteral("One frame back / forward"),
        {{Qt::Key_Left, [this] { _session->Step(-1); }}, {Qt::Key_Right, [this] { _session->Step(1); }}});
    add(navigate, QStringLiteral("50 frames back / forward"),
        {{QKeySequence(Qt::SHIFT | Qt::Key_Left), [this] { _session->Step(-50); }},
         {QKeySequence(Qt::SHIFT | Qt::Key_Right), [this] { _session->Step(50); }}});
    add(navigate, QStringLiteral("First / last frame"),
        {{Qt::Key_Home, [this] { _session->ToStart(); }}, {Qt::Key_End, [this] { _session->ToEnd(); }}});
    add(navigate, QStringLiteral("Add / remove a mark at the playhead"),
        {{Qt::Key_M, [this] { _session->ToggleMarkHere(); }}});
    add(timeline, QStringLiteral("Fit the whole history"), {{Qt::Key_F, [this] { _timeline->FitAll(); }}});
    add(timeline, QStringLiteral("Expand / collapse the blocks under the filmstrip"),
        {{Qt::Key_E, [this] { _timeline->SetExpanded(!_timeline->Expanded()); }}});
    add(timeline, QStringLiteral("Zoom in"),
        {{Qt::Key_Plus, [this] { _timeline->ZoomBy(1.5); }}, {Qt::Key_Equal, [this] { _timeline->ZoomBy(1.5); }}});
    add(timeline, QStringLiteral("Zoom out"), {{Qt::Key_Minus, [this] { _timeline->ZoomBy(1 / 1.5); }}});
    const QString find = QStringLiteral("Find");
    add(find, QStringLiteral("Find: when did it happen"),
        {{QKeySequence(Qt::CTRL | Qt::Key_F), [this] { _findBar->OpenFind(); }},
         {Qt::Key_Slash, [this] { _findBar->OpenFind(); }}});
    add(find, QStringLiteral("The next / previous hit from the playhead"),
        {{Qt::Key_F3, [this] { _findBar->Run(Finder::Mode::Next); }},
         {QKeySequence(Qt::SHIFT | Qt::Key_F3), [this] { _findBar->Run(Finder::Mode::Previous); }}});
    add(find, QStringLiteral("Why: where a value came from"),
        {{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), [this] { _findBar->OpenWhy(); }}});
    add(find, QStringLiteral("Add a watch track (a variable over time)"),
        {{QKeySequence(Qt::CTRL | Qt::Key_W), [this] { _timeline->EditWatch(-1); }}});
    add(find, QStringLiteral("Stop the search, close the bar"),
        {{Qt::Key_Escape, [this] {
            if (_findBar->isVisible())
                _findBar->Escape();
        }}});
    add(navigate, QStringLiteral("Previous / next barrier (where a replay stops)"),
        {{Qt::Key_BracketLeft, [this] { _timeline->GoToBarrier(false); }},
         {Qt::Key_BracketRight, [this] { _timeline->GoToBarrier(true); }}});
    add(timeline, QStringLiteral("New branch at the playhead (asks a name)"),
        {{Qt::Key_B, [this] { _timeline->NewBranchHere(); }}});
    add(timeline, QStringLiteral("Switch back to the branch left last"),
        {{QKeySequence(Qt::SHIFT | Qt::Key_B), [this] { _session->SwitchBack(); }}});
    add(timeline, QStringLiteral("Delete the selected branch (asks first)"),
        {{Qt::Key_Delete, [this] { _timeline->DeleteSelectedBranch(); }},
         {Qt::Key_Backspace, [this] { _timeline->DeleteSelectedBranch(); }}});

    // The mouse on the timeline (timelineview.cpp): listed, bound there
    const QString mouse = QStringLiteral("Mouse");
    // The Shift key in the platform's notation, as the keycaps above write it ("⇧" on macOS, "Shift+" elsewhere)
    const QString shift = QKeySequence(Qt::SHIFT | Qt::Key_Left).toString(QKeySequence::NativeText).chopped(
        QKeySequence(Qt::Key_Left).toString(QKeySequence::NativeText).size());
    const QString ctrl = QKeySequence(Qt::CTRL | Qt::Key_Left).toString(QKeySequence::NativeText).chopped(
        QKeySequence(Qt::Key_Left).toString(QKeySequence::NativeText).size());
    hints.append({mouse, QStringLiteral("click / drag"), QStringLiteral("Move the playhead (a play goes on)")});
    hints.append({mouse, QStringLiteral("click a lane"), QStringLiteral("Switch to that branch there, select it")});
    hints.append({mouse, QStringLiteral("right-click a name"),
                  QStringLiteral("Branch menu: switch, new branch, rename, tags, note, color, pin, save, prune, delete "
                                 "(also on the inspector)")});
    hints.append({mouse, QStringLiteral("wheel / pinch"), QStringLiteral("Zoom about the pointer")});
    hints.append({mouse, shift + QStringLiteral("wheel / swipe"), QStringLiteral("Pan")});
    hints.append({mouse, QStringLiteral("right / middle drag"), QStringLiteral("Pan")});
    hints.append({mouse, QStringLiteral("wheel on the tree"), QStringLiteral("Scroll the lanes")});
    hints.append({mouse, QStringLiteral("drag a watch's name"), QStringLiteral("Move the watch to another row")});
    hints.append({mouse, QStringLiteral("right-click a memory cell"), QStringLiteral("Watch that band, find a change or code in it")});
    hints.append({mouse, ctrl + QStringLiteral("wheel on the memory map"), QStringLiteral("More or fewer address bands")});
    hints.append({mouse, QStringLiteral("right-click a key's hold"), QStringLiteral("When the program read it (Find)")});
    hints.append({mouse, QStringLiteral("click a ruler diamond"), QStringLiteral("Go to that barrier (hover: what it is)")});
    hints.append({mouse, QStringLiteral("double-click ruler"), QStringLiteral("Fit the whole history")});
    hints.append({mouse, QStringLiteral("right-click"), QStringLiteral("Mark and ruler menu")});

    add(QStringLiteral("Help"), QStringLiteral("This card"),
        {{Qt::Key_Question, [this] { _hud->Toggle(); }}, {Qt::Key_F1, [this] { _hud->Toggle(); }}});
    _hud->SetHints(std::move(hints));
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

void MainWindow::FitTimelineHeight()
{
    auto* rows = qobject_cast<QSplitter*>(_splitters[0]);
    if (rows == nullptr || rows->count() != 2)
        return;
    const QList<int> sizes = rows->sizes();
    const int total = sizes[0] + sizes[1];
    if (total <= 0)
        return;
    const bool expanded = _timeline->Expanded();
    if (expanded != _timelineSizedExpanded || !_timelineFitOnce)
    {
        // Expanded or collapsed (or the first fit): the height the person last dragged for that view, else a fit
        _timelineSizedExpanded = expanded;
        _timelineFitOnce = true;
        const int saved = QSettings().value(LowerHeightKey(expanded), 0).toInt();
        _timelineSized = saved > 0;
        if (_timelineSized)
        {
            const int want = std::clamp(saved, _transport->sizeHint().height() + 60, std::max(120, total - 120));
            rows->setSizes({total - want, want});
            return;
        }
    }
    if (_timelineSized)
        return;
    const int bar = _timelineScroll->isVisible() ? TimelineScrollBar::kHeight : 0;
    const int extra = _transport->sizeHint().height() + bar;
    const int want = std::clamp(_timeline->sizeHint().height() + extra, _timeline->minimumSizeHint().height() + extra,
                                total * 3 / 5);
    rows->setSizes({total - want, want});
}

}  // namespace studio
