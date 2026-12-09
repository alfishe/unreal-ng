#include "hostcontrollers.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLockFile>
#include <QMetaObject>
#include <QSettings>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextEdit>
#include <QThread>

#include <algorithm>
#include <filesystem>
#include <functional>

#include "3rdparty/message-center/messagecenter.h"
#include "common/filehelper.h"
#include "emulator/emulator.h"
#include "emulator/emulatorbinding.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/keyboard/pckey.h"
#include "emulator/actions/contextstate.h"
#include "emulator/keyboardmanager.h"
#include "platform/windowlesssession.h"
#ifdef __linux__
#include "platform/linux/steamoverlay.h"
#endif
#include "platform/windows/wheelmenu_windows.h"

#ifdef ENABLE_CONTROLLERS
#include "clientqueue.h"
#include "debugger/ttd/timetravelhooks.h"
#include "devicedatabase.h"
#include "devicesfeed.h"
#include "emulator/config.h"
#include "emulator/io/controllers/controllercontrol.h"
#include "emulator/io/controllers/controllermanager.h"
#include "router/zxkeys.h"
#include "emulator/monitoring/hostdevices.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "haptics/profilehaptics.h"
#include "hostcontrols.h"
#include "platform/processinfo.h"
#include "profiles/json.h"
#include "profiles/memoryprofilemarkup.h"
#include "debugger/debugmanager.h"
#include "router/inputrouter.h"
#ifdef ENABLE_SWSIGNATURE
#include "profilesigner.h"
#endif

using namespace controllers;

namespace
{
constexpr const char* kKeyboard = "kbd:system";

/// The signature hook (C6, D7): the signature library's, else the file's SHA-256 alone
ProgramSigner MakeSigner()
{
#ifdef ENABLE_SWSIGNATURE
    return unrealng::swsignature::ProfileSigner();
#else
    ProgramSigner signer;
    signer.bytes = [](const uint8_t* data, size_t size, const std::string&, ProfileContext& context, std::string&) {
        context.signatures.clear();
        context.fileSet.clear();
        QCryptographicHash hash(QCryptographicHash::Sha256);
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(data), static_cast<qsizetype>(size)));
        context.fileSha256 = {hash.result().toHex().toStdString()};
        return true;
    };
    signer.file = [](const std::string& path, ProfileContext& context, std::string& error) {
        context.signatures.clear();
        context.fileSha256.clear();
        context.fileSet.clear();
        QFile file(QString::fromStdString(path));
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly) || !hash.addData(&file))
        {
            error = "cannot read '" + path + "'";
            return false;
        }
        context.fileSha256 = {hash.result().toHex().toStdString()};
        return true;
    };
    return signer;
#endif
}

}  // namespace
#endif

HostControllers::HostControllers(EmulatorBinding* binding, QObject* parent) : QObject(parent), _binding(binding)
{
    _debugLayer = QSettings().value("Controllers/DebugLayer", false).toBool();
    _soundHaptics = QSettings().value("Controllers/SoundHaptics", false).toBool();
    _soundHapticsDsp = QSettings().value("Controllers/SoundHapticsDsp", false).toBool();
    _driveHaptics = QSettings().value("Controllers/DriveHaptics", true).toBool();
    _globalShortcuts = QSettings().value("Controllers/GlobalShortcuts", false).toBool();
    _pauseOnDisconnect = QSettings().value("Controllers/PauseOnDisconnect", false).toBool();
#ifdef ENABLE_CONTROLLERS
    // The user's device entries over the compiled-in database (device-database.md §7), before a device is matched
    {
        QFile user(QDir(UserControllersDir()).filePath("devices.user.json"));
        std::string error;
        if (user.exists() && user.open(QIODevice::ReadOnly) &&
            !DeviceDatabase::SetUser(user.readAll().toStdString(), error))
            qWarning("controllers: %s: %s", qPrintable(user.fileName()), error.c_str());
    }
    _service = std::make_unique<HostInputService>();
    // The window keyboard: its debug bindings are the debugger's shortcuts; it never drives a connector
    _service->Router().SetRole(kKeyboard, DeviceRole::DebuggerRemote);
    _service->SetHapticsDspDefaults(_soundHapticsDsp);
    _service->OnDeviceAdded({kKeyboard, tr("Keyboard").toStdString(), "keyboard", "keyboard", "qt"});
    std::vector<std::string> errors;
    _profiles.LoadDirectory(UserProfileDir().toStdString(), ProfileScope::User, errors);
    // The promoted devices' old ids (architecture.md §5): profiles naming a `gc:` id follow its IOHID id
    std::string aliasError;
    if (!_profiles.LoadAliases(UserProfileDir().toStdString(), aliasError))
        errors.push_back(aliasError);
    // The shipped game profiles: the index now, a profile when a loaded file or a manual choice names it
    _profiles.OpenGames(FileHelper::GetResourcesPath() + "/software", errors);
    for (const std::string& error : errors)
        qWarning("controllers: %s", error.c_str());
    HostInputSessionEvents events;
    events.notice = [this](const std::string& text) { emit notice(QString::fromStdString(text)); };
    events.autoDecided = [this](const std::string& text) { emit autoDecided(QString::fromStdString(text)); };
    events.menuKeysChanged = [this](bool on) { emit menuKeysChanged(on); };
    events.resolved = [this] { emit changed(); };
    events.gameVideoChanged = [this] { emit gameVideoChanged(); };
    events.warning = [](const std::string& text) { qWarning("controllers: %s", text.c_str()); };
    _session = std::make_unique<HostInputSession>(*_service, _profiles, MakeSigner(), std::move(events));
    _session->SetUserProfileDir(UserProfileDir().toStdString());
    _session->SetDebugLayer(_debugLayer);
    _session->SetSoundHaptics(_soundHaptics);
    _session->SetSoundHapticsDsp(_soundHapticsDsp);
    _session->SetDriveHaptics(_driveHaptics);
    // Program loads, resets and breakpoints: handled on the GUI thread
    _session->StartObserving([this](std::function<void()> task) {
        QMetaObject::invokeMethod(this, std::move(task), Qt::QueuedConnection);
    });
    _service->Router().SetActionSink([this](const ActionEvent& event) {
        HostActionEvent out;
        out.action = QString::fromStdString(event.action);
        out.pressed = event.pressed;
        out.value = event.value;
        out.device = QString::fromStdString(event.device);
        out.turn = event.turn;
        out.rate = event.rate;
        if (!event.params.IsNull())
            out.params = QString::fromStdString(event.params.Dump());
        out.instance = QString::fromStdString(event.instance);
        QMetaObject::invokeMethod(this, [this, out] { emit actionTriggered(out); }, Qt::QueuedConnection);
    });
    // A pad's layer key takes the instance into the debugger: every surface follows, not only that pad
    _service->Router().SetLayerSink([this](const HostDeviceId& device, const std::string& instance, bool up) {
        QMetaObject::invokeMethod(this, [this, device, instance, up] { onDebugLayer(device, instance, up); },
                                  Qt::QueuedConnection);
    });
    // A windowless session opens no gamepad, HID device or Surface Dial: they are the person's at the desk
    if (WindowlessSessionUses("controllers"))
        _service->StartNative();
    // Several clients on the machine see the same devices: the one activated last owns them. The temporary folder is
    // the user's own (TMPDIR on macOS, %TEMP% on Windows); on Linux /tmp is shared, so the name carries the user.
    // A windowless session never takes them from a window
    if (!IsWindowlessSession())
    {
        const QString user = qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME"));
        _ownersPath = QDir(QDir::tempPath()).filePath("unreal-ng-controllers-" + user + ".owners");
        connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state == Qt::ApplicationActive)
                claimControllers();
        });
        if (QGuiApplication::applicationState() == Qt::ApplicationActive)
            claimControllers();
        else
            updateOwner();
#ifdef __linux__
        if (auto overlay = std::make_shared<gamescope::SteamOverlay>(); overlay->Available())
        {
            _steamOverlay = overlay;
            _steamOverlayTimer = new QTimer(this);
            connect(_steamOverlayTimer, &QTimer::timeout, this, &HostControllers::checkSteamOverlay);
            _steamOverlayTimer->start(50);
        }
#endif
    }
    // The host verbs of the automation surfaces run here, on the GUI thread
    HostInputSessionOwner::Hooks hooks;
    hooks.setManualProfile = [this](const std::string& id) { SetManualProfile(id); };
    hooks.reapply = [this] { Reapply(); };
    _controlOwner = std::make_unique<HostInputSessionOwner>(*_session, UserControllersDir().toStdString(),
                                                            std::move(hooks));
    HostInputControl::SetOwner(_controlOwner.get(), [](const std::function<void()>& task) {
        QCoreApplication* app = QCoreApplication::instance();
        if (app == nullptr || QThread::currentThread() == app->thread())
            task();
        else
            QMetaObject::invokeMethod(app, [&task] { task(); }, Qt::BlockingQueuedConnection);
    });
    // markup save from any plane: the profiles are this object's, so the write runs on the GUI thread too
    markup::SetProfileSaver([this](Emulator& emulator, const markup::SaveRequest& request) {
        markup::Reply reply;
        QCoreApplication* app = QCoreApplication::instance();
        if (app == nullptr || QThread::currentThread() == app->thread())
            reply = _session->SaveMarkup(emulator, request);
        else
            QMetaObject::invokeMethod(
                this, [this, &emulator, &request, &reply] { reply = _session->SaveMarkup(emulator, request); },
                Qt::BlockingQueuedConnection);
        return reply;
    });
    // The context of an instance changed (ctx.set on any plane, the GUI's own panes): the router follows it
    _contextObserver = MessageCenter::DefaultMessageCenter().AddObserver(NC_SURFACE_CONTEXT, [this](int, Message*) {
        QMetaObject::invokeMethod(this, [this] { followContext(); }, Qt::QueuedConnection);
    });
#endif
    connect(_binding, &EmulatorBinding::bound, this, &HostControllers::onBound);
    connect(_binding, &EmulatorBinding::unbound, this, &HostControllers::onUnbound);
    // ui-ux.md §7: a 250 ms poll of the revisions, nothing else while nothing changes
    connect(&_timer, &QTimer::timeout, this, &HostControllers::poll);
    _timer.start(250);
    if (_binding->emulator() != nullptr)
        onBound();
}

HostControllers::~HostControllers()
{
    _timer.stop();  // no poll over a half torn-down object
    if (_mainWindow != nullptr || _debuggerWindow != nullptr)
        qApp->removeEventFilter(this);
    onUnbound();
#ifdef ENABLE_CONTROLLERS
    HostInputControl::SetOwner(nullptr);
    markup::SetProfileSaver({});
    monitoring::HostDevices::Instance().Withdraw();
    MessageCenter::DefaultMessageCenter().RemoveObserverById(NC_SURFACE_CONTEXT, _contextObserver);
    releaseWheelMenu();
    _session.reset();
    _service->Router().SetActionSink(nullptr);
    _service->Router().SetLayerSink(nullptr);
    _service->Stop();
    leaveControllers();
#endif
}

void HostControllers::SetSoundHapticsDsp(bool on)
{
    if (on == _soundHapticsDsp)
        return;
    _soundHapticsDsp = on;
    QSettings().setValue("Controllers/SoundHapticsDsp", on);
#ifdef ENABLE_CONTROLLERS
    _session->SetSoundHapticsDsp(on);
#endif
}

void HostControllers::SetDriveHaptics(bool on)
{
    if (on == _driveHaptics)
        return;
    _driveHaptics = on;
    QSettings().setValue("Controllers/DriveHaptics", on);
#ifdef ENABLE_CONTROLLERS
    _session->SetDriveHaptics(on);
#endif
}

void HostControllers::SetDriveHapticsAllowed(bool allowed)
{
    if (allowed == _driveHapticsAllowed)
        return;
    _driveHapticsAllowed = allowed;
#ifdef ENABLE_CONTROLLERS
    _session->SetDriveHapticsAllowed(allowed);
#endif
}

void HostControllers::SetSoundHaptics(bool on)
{
    if (on == _soundHaptics)
        return;
    _soundHaptics = on;
    QSettings().setValue("Controllers/SoundHaptics", on);
#ifdef ENABLE_CONTROLLERS
    _session->SetSoundHaptics(on);
#endif
}

void HostControllers::SetPauseOnDisconnect(bool on)
{
    _pauseOnDisconnect = on;
    QSettings().setValue("Controllers/PauseOnDisconnect", on);
}

void HostControllers::SetGlobalShortcuts(bool on)
{
    if (on == _globalShortcuts)
        return;
    _globalShortcuts = on;
    QSettings().setValue("Controllers/GlobalShortcuts", on);
}

void HostControllers::SetShortcutWindows(QWidget* main, QWidget* debugger)
{
    if (_mainWindow == nullptr && _debuggerWindow == nullptr)
    {
        qApp->installEventFilter(this);
        connect(qApp, &QApplication::focusChanged, this, &HostControllers::updateGuiContext, Qt::UniqueConnection);
        connect(qApp, &QGuiApplication::focusWindowChanged, this, &HostControllers::updateGuiContext,
                Qt::UniqueConnection);
    }
    _mainWindow = main;
    _debuggerWindow = debugger;
}

void HostControllers::SetContextWidgets(std::vector<std::pair<QWidget*, std::string>> widgets, QWidget* ttdPanel)
{
    _contextWidgets = std::move(widgets);
    _ttdPanel = ttdPanel;
    connect(qApp, &QApplication::focusChanged, this, &HostControllers::updateGuiContext, Qt::UniqueConnection);
}

void HostControllers::OnDebuggerVisible(bool visible)
{
    if (visible)
        return;
    _guiPane.clear();
    releaseGuiContext("debug");
}

void HostControllers::OnTtdPanelVisible(bool visible)
{
    // Shown it sets nothing: the context is where the focus is (the panel open beside a game keeps the pads in it)
    if (visible)
        return;
    if (_guiPane == actions::ContextState::kTtd)
        _guiPane.clear();
    releaseGuiContext(actions::ContextState::kTtd);
}

void HostControllers::updateGuiContext()
{
    QWidget* active = QApplication::activeWindow();
    if (active == nullptr)
        return;  // another application has the focus: the surfaces keep what they drove
    QWidget* focus = QApplication::focusWidget();
    const auto inside = [focus](QWidget* widget) {
        return focus != nullptr && widget != nullptr && (widget == focus || widget->isAncestorOf(focus));
    };
    std::string pane;
    for (const auto& [widget, context] : _contextWidgets)
        if (inside(widget))
            pane = context;
    if (pane.empty() && inside(_ttdPanel))
        pane = actions::ContextState::kTtd;
    const bool debugger = _debuggerWindow != nullptr && _debuggerWindow->isVisible() &&
                          (active == _debuggerWindow || inside(_debuggerWindow));
    if (pane.empty() && debugger)
        pane = "debug";
    if (pane == _guiPane)
        return;
    const std::string left = _guiPane;
    _guiPane = pane;
    Emulator* emulator = _binding->emulator();
    if (pane.empty())
    {
        // Out of the pane, panel or debugger window: what the GUI set there goes back to the default
        if (!left.empty())
            releaseGuiContext(left == actions::ContextState::kTtd ? left : std::string("debug"));
        return;
    }
    if (pane == "debug" && emulator != nullptr)
    {
        const std::string now = actions::ContextState::Instance().Get(emulator->GetId(), emulator).context;
        if (now == pane || now.rfind("debug.", 0) == 0)
            return;  // the debugger window keeps a `debug.*` context somebody set: it is in the debugger already
    }
    setGuiContext(pane);  // entering a pane sets its context once; another setter's later one stays until then
}

void HostControllers::onDebugLayer(const std::string& device, const std::string& instance, bool up)
{
#ifdef ENABLE_CONTROLLERS
    std::shared_ptr<Emulator> emulator = EmulatorManager::GetInstance()->GetEmulator(instance);
    if (!emulator)
        return;
    actions::ContextState& contexts = actions::ContextState::Instance();
    const std::string by = "host-device:" + device;
    std::string error;
    if (up)
    {
        const actions::ContextInfo before = contexts.Get(instance, emulator.get());
        if (InputRouter::FollowsIntoDebug(before.context, false))
            return;  // in the debugger already: the key changes nothing anybody else follows
        _layerContexts[device] = {instance, before};
        if (!contexts.Set(instance, emulator.get(), "debug", by, error))
            qWarning("controllers: context 'debug': %s", error.c_str());
        return;
    }
    const auto held = _layerContexts.find(device);
    if (held == _layerContexts.end())
        return;
    const HeldContext restore = held->second;
    _layerContexts.erase(held);
    // Somebody set another context while the key was held: the last setter wins (Q-5), the key restores nothing
    const actions::ContextInfo now = contexts.Get(restore.instance, emulator.get());
    if (now.by != by || now.context != "debug")
        return;
    const std::string context = restore.before.set ? restore.before.context : std::string{};
    const std::string setter = restore.before.set ? restore.before.by : by;
    if (!contexts.Set(restore.instance, emulator.get(), context, setter, error))
        qWarning("controllers: context '%s': %s", context.c_str(), error.c_str());
#else
    (void)device;
    (void)instance;
    (void)up;
#endif
}

void HostControllers::setGuiContext(const std::string& context)
{
    Emulator* emulator = _binding->emulator();
    if (emulator == nullptr)
        return;
    std::string error;
    if (!actions::ContextState::Instance().Set(emulator->GetId(), emulator, context, "gui", error))
        qWarning("controllers: context '%s': %s", context.c_str(), error.c_str());
    followContext();
}

void HostControllers::releaseGuiContext(const std::string& prefix)
{
    Emulator* emulator = _binding->emulator();
    if (emulator == nullptr)
        return;
    const actions::ContextInfo info = actions::ContextState::Instance().Get(emulator->GetId(), emulator);
    if (info.set && info.by == "gui" && info.context.compare(0, prefix.size(), prefix) == 0)
        setGuiContext({});
}

void HostControllers::followContext()
{
#ifdef ENABLE_CONTROLLERS
    // Every instance: a device pinned to one follows that one's context. The default (Q-7: `ttd` while a history
    // exists) is also read by the poll
    EmulatorManager* manager = EmulatorManager::GetInstance();
    for (const std::string& id : manager->GetEmulatorIds())
    {
        std::shared_ptr<Emulator> emulator = manager->GetEmulator(id);
        if (!emulator)
            continue;
        const actions::ContextInfo info = actions::ContextState::Instance().Get(id, emulator.get());
        _service->Router().SetContext(id, info.context, info.set);
    }
    Emulator* bound = _binding->emulator();
    // A surface entering a debug context (`debug`, `debug.disasm`: the deck's DEBUG menu, a debug layer) opens the
    // debugger once; the GUI's own panes set those too, and a debugger closed while the deck stays there stays closed
    if (bound != nullptr)
    {
        const actions::ContextInfo info = actions::ContextState::Instance().Get(bound->GetId(), bound);
        const bool debug = info.context == "debug" || info.context.rfind("debug.", 0) == 0;
        const bool surface = info.by.rfind("companion", 0) == 0 || info.by.rfind("host-device", 0) == 0;
        if (debug && _debugContextOf != bound->GetId() && surface && _openDebugger)
            _openDebugger();
        _debugContextOf = debug ? bound->GetId() : std::string();
    }
    const bool follow = bound != nullptr && _service->Router().PlayersFollow(bound->GetId());
    if (follow == _playersFollow)
        return;
    _playersFollow = follow;
    if (!_debugLayer)
        Reapply();  // the pads' debug profiles: applied while the context has them in the debugger
    const std::vector<HostDeviceInfo> devices = _service->Router().Devices();
    const bool pads = std::any_of(devices.begin(), devices.end(), [this](const HostDeviceInfo& device) {
        return device.family != "keyboard" && device.family != "mouse" &&
               _service->Router().Role(device.id) == DeviceRole::Player;
    });
    if (pads)
        emit notice(follow ? tr("Game pads drive the debugger") : tr("Game pads drive the game"));
#endif
}

void HostControllers::PlayMarks(const std::string& device, const std::vector<std::string>& marks)
{
#ifdef ENABLE_CONTROLLERS
    _service->PlayMarks(device, marks);
#else
    (void)device;
    (void)marks;
#endif
}

std::string HostControllers::KeyControlOf(const QKeyEvent* event)
{
#ifdef ENABLE_CONTROLLERS
    const PcKey key = KeyboardManager::mapQtEventToPcKey(event);
    switch (key)
    {
        case PcKey::None:
        case PcKey::LeftShift:
        case PcKey::RightShift:
        case PcKey::LeftCtrl:
        case PcKey::RightCtrl:
        case PcKey::LeftAlt:
        case PcKey::RightAlt:
        case PcKey::LeftGui:
        case PcKey::RightGui:
            return {};
        default:
            break;
    }
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    uint8_t held = 0;
    if (modifiers.testFlag(Qt::ControlModifier))
        held |= kKeyCtrl;
    if (modifiers.testFlag(Qt::AltModifier))
        held |= kKeyAlt;
    if (modifiers.testFlag(Qt::ShiftModifier))
        held |= kKeyShift;
    if (modifiers.testFlag(Qt::MetaModifier))
        held |= kKeyMeta;
    return KeyControl(pckey::Name(key), held);
#else
    (void)event;
    return {};
#endif
}

bool HostControllers::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();
    if (type != QEvent::KeyPress && type != QEvent::KeyRelease && type != QEvent::ShortcutOverride)
        return QObject::eventFilter(watched, event);
    // The debugger window always, the main window with global shortcuts on; a dialog never
    QWidget* window = QApplication::activeWindow();
    if (window == nullptr || !(window == _debuggerWindow || (_globalShortcuts && window == _mainWindow)))
        return QObject::eventFilter(watched, event);
    auto* key = static_cast<QKeyEvent*>(event);
    if (type == QEvent::ShortcutOverride)
    {
        // A bound key comes as a key press, not as a menu shortcut of the window
#ifdef ENABLE_CONTROLLERS
        const std::string control = KeyControlOf(key);
        if (!control.empty() && _service->Router().Consumes(kKeyboard, control))
            event->accept();
#endif
        return QObject::eventFilter(watched, event);
    }
    return shortcutKey(key, type == QEvent::KeyPress) || QObject::eventFilter(watched, event);
}

bool HostControllers::shortcutKey(const QKeyEvent* event, bool pressed)
{
#ifdef ENABLE_CONTROLLERS
    const int code = static_cast<int>(KeyboardManager::mapQtEventToPcKey(event));
    auto held = _heldKeys.find(code);
    if (!pressed)
    {
        // An event that propagates to the parent comes again: the first one released it
        if (held == _heldKeys.end() || event->isAutoRepeat())
            return held != _heldKeys.end() && held->second.taken;
        const HeldKey key = held->second;
        _heldKeys.erase(held);
        _service->OnControl({kKeyboard, key.control, 0, 0});
        return key.taken;
    }
    if (held != _heldKeys.end())
        return held->second.taken;  // the auto-repeat, or the same press seen by a parent
    const std::string control = KeyControlOf(event);
    if (control.empty())
        return false;
    // A text field keeps its keys: there only the function keys are shortcuts
    QWidget* focus = QApplication::focusWidget();
    const auto* line = qobject_cast<QLineEdit*>(focus);
    const auto* text = qobject_cast<QTextEdit*>(focus);
    const auto* plain = qobject_cast<QPlainTextEdit*>(focus);
    const bool editing = (line != nullptr && !line->isReadOnly()) || (text != nullptr && !text->isReadOnly()) ||
                         (plain != nullptr && !plain->isReadOnly()) || qobject_cast<QAbstractSpinBox*>(focus);
    const PcKey key = static_cast<PcKey>(code);
    if (editing && !(key >= PcKey::Function1 && key <= PcKey::Function12))
        return false;
    const bool taken = _service->Router().Consumes(kKeyboard, control);
    _heldKeys[code] = {control, taken};
    _service->OnControl({kKeyboard, control, 1, 0});
    return taken;
#else
    (void)event;
    (void)pressed;
    return false;
#endif
}

void HostControllers::SetManualProfile(const std::string& id)
{
    if (id == _manualProfile)
        return;
    _manualProfile = id;
    Reapply();
}

void HostControllers::SetDebugLayer(bool on)
{
    if (on == _debugLayer)
        return;
    _debugLayer = on;
    QSettings().setValue("Controllers/DebugLayer", on);
    Reapply();
}

Emulator* HostControllers::BoundEmulator() const
{
    return _binding->emulator();
}

EmulatorContext* HostControllers::BoundContext() const
{
    return _binding->context();
}

void HostControllers::onBound()
{
#ifdef ENABLE_CONTROLLERS
    onUnbound();
    std::shared_ptr<Emulator> emulator = _binding->emulatorShared();
    _session->Attach(emulator);
    if (_session->Attached() == nullptr)
        return;
    followContext();
    Reapply();
#endif
}

void HostControllers::onUnbound()
{
#ifdef ENABLE_CONTROLLERS
    if (_session)
        _session->Detach();
#endif
}

#ifdef ENABLE_CONTROLLERS
namespace
{
/// The owners file is read again after this many polls even when its time and size say nothing changed (a file system
/// whose times are coarse: two edits in the same second, the same size): 2 s at the 250 ms poll
constexpr int kOwnersRereadPolls = 8;

bool ClientAlive(int64_t pid)
{
    return pid > 0 && pid <= UINT32_MAX && platform::IsProcessAlive(static_cast<uint32_t>(pid));
}

/// Edit the owners file under its lock; false when the lock or the write failed
bool EditOwners(const QString& path, const std::function<void(std::vector<int64_t>&)>& edit)
{
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(500))
        return false;
    std::vector<int64_t> pids;
    QFile in(path);
    if (in.open(QIODevice::ReadOnly))
        pids = ClientQueue::Parse(in.readAll().toStdString());
    in.close();
    edit(pids);
    QSaveFile out(path);  // a reader without the lock sees the old list or the new one, never half of it
    if (!out.open(QIODevice::WriteOnly))
        return false;
    out.write(QByteArray::fromStdString(ClientQueue::Format(pids)));
    return out.commit();
}
}  // namespace

void HostControllers::claimControllers()
{
    if (_ownersPath.isEmpty())
        return;
    const int64_t self = platform::CurrentProcessId();
    if (!EditOwners(_ownersPath, [self](std::vector<int64_t>& pids) { ClientQueue::Claim(pids, self, ClientAlive); }))
        qWarning("controllers: cannot write %s", qPrintable(_ownersPath));
    updateOwner();
}

void HostControllers::leaveControllers()
{
    if (_ownersPath.isEmpty())
        return;
    const int64_t self = platform::CurrentProcessId();
    EditOwners(_ownersPath, [self](std::vector<int64_t>& pids) { ClientQueue::Leave(pids, self); });
}

void HostControllers::updateOwner()
{
    if (_ownersPath.isEmpty())
        return;
    // At every poll: the file is read again only when it changed (a client claimed or left: QSaveFile puts a new one
    // in place); else the processes of its last list are asked whether they live (an owner that quit or crashed leaves
    // the file as it was). Two stat calls instead of an open and a read: 15 us instead of 108 us of the GUI thread per
    // poll (macOS, measured 2026-11-27)
    std::error_code error;
    const std::filesystem::path path = FileHelper::ToFsPath(_ownersPath.toStdString());
    const std::filesystem::file_time_type time = std::filesystem::last_write_time(path, error);
    const std::uintmax_t size = error ? 0 : std::filesystem::file_size(path, error);
    if (error || time != _ownersTime || size != _ownersSize || --_ownersPollsLeft <= 0)
    {
        _ownerPids.clear();
        QFile file(_ownersPath);
        if (file.open(QIODevice::ReadOnly))
            _ownerPids = ClientQueue::Parse(file.readAll().toStdString());
        _ownersTime = error ? std::filesystem::file_time_type{} : time;
        _ownersSize = error ? 0 : size;
        _ownersPollsLeft = error ? 0 : kOwnersRereadPolls;
    }
    const std::vector<int64_t>& pids = _ownerPids;
    const int64_t self = platform::CurrentProcessId();
    int64_t owner = ClientQueue::Owner(pids, ClientAlive);
    if (owner == 0)
    {
        // Nobody lives in the queue (the owner quit or crashed and nobody was active before it): the first to see it
        // takes the devices
        EditOwners(_ownersPath, [self](std::vector<int64_t>& list) {
            if (ClientQueue::Owner(list, ClientAlive) == 0)
                ClientQueue::Claim(list, self, ClientAlive);
        });
        QFile again(_ownersPath);
        if (again.open(QIODevice::ReadOnly))
            owner = ClientQueue::Owner(ClientQueue::Parse(again.readAll().toStdString()), ClientAlive);
    }
    const bool owns = owner == self && !_steamOverlayUp;
    if (owns == _service->Owner())
        return;
    qInfo("controllers: %s",
          owns              ? "this window owns the controllers again"
          : _steamOverlayUp ? "Steam's menu is over the window, the controllers are Steam's"
                            : qPrintable(QString("another unreal-ng (pid %1) owns the controllers").arg(owner)));
    _service->SetOwner(owns);
    emit changed();
}

void HostControllers::checkSteamOverlay()
{
#ifdef __linux__
    const bool up = _steamOverlay != nullptr && _steamOverlay->Up();
    if (up == _steamOverlayUp)
        return;
    _steamOverlayUp = up;
    updateOwner();
#endif
}
#endif

void HostControllers::poll()
{
#ifdef ENABLE_CONTROLLERS
    uint64_t machine = 0;
    if (EmulatorContext* context = _binding->context())
        if (context->pControllerManager != nullptr)
            machine = context->pControllerManager->Revision();
    updateOwner();
    _session->Poll(QGuiApplication::applicationState() == Qt::ApplicationActive);
    followContext();
    updateWheelMenu();  // a window may have got its native handle
    if (_service->Revision() == _revision && machine == _machineRevision)
    {
        publishDevices();
        return;
    }
    _revision = _service->Revision();
    _machineRevision = machine;
    const auto promotions = _service->TakePromotions();
    for (const auto& [from, to] : promotions)
        _profiles.AddAlias(from, to);
    if (!promotions.empty())
    {
        std::string error;
        if (!_profiles.SaveAliases(UserProfileDir().toStdString(), error))
            qWarning("controllers: %s", error.c_str());
    }

    const std::vector<HostDeviceInfo> devices = _service->Router().Devices();
    std::vector<HostDeviceInfo> arrived;
    for (const HostDeviceInfo& device : devices)
        if (device.id != kKeyboard && std::find(_known.begin(), _known.end(), device.id) == _known.end())
            arrived.push_back(device);
    std::vector<std::pair<std::string, bool>> gone;  // name, a player
    for (const HostDeviceId& id : _known)
        if (std::none_of(devices.begin(), devices.end(), [&id](const HostDeviceInfo& device) { return device.id == id; }))
        {
            const auto it = _knownNames.find(id);
            if (it != _knownNames.end())
                gone.push_back(it->second);
        }
    _known.clear();
    _knownNames.clear();
    const auto player = [](const HostDeviceInfo& device) {
        return device.family != "keyboard" && device.family != "mouse" &&
               DeviceDatabase::Active()->ForFamily(device.family, device.layout).player;
    };
    for (const HostDeviceInfo& device : devices)
    {
        _known.push_back(device.id);
        _knownNames[device.id] = {device.name, player(device)};
    }
    _wheelConnected = WheelClaim::AnyWheel(devices, *DeviceDatabase::Active());
    updateWheelMenu();
    Reapply();  // the arrived pads have their player connectors now

    // ui-ux.md §8: the first connection of a pad on this computer gets the toast, a known one the status line
    QStringList seen = QSettings().value("Controllers/SeenDevices").toStringList();
    for (const HostDeviceInfo& device : arrived)
    {
        const QString name = QString::fromStdString(device.name);
        if (!player(device))
        {
            emit notice(tr("%1 connected").arg(name));
            continue;
        }
        // Seen by family and name, not by id: a Bluetooth pad gets a new id on another adapter
        const QString key = QString::fromStdString(device.family + "|" + device.name);
        const bool first = !seen.contains(key);
        if (first)
            seen << key;
        QString connector;
        const std::string plugged = _service->Router().PlayerConnector(device.id);
        if (EmulatorContext* context = _binding->context(); context != nullptr && !plugged.empty() &&
                                                           context->pControllerManager != nullptr)
        {
            const int index = context->pControllerManager->Find(plugged);
            if (index >= 0)
                connector = connectorview::DisplayName(context->pControllerManager->At(static_cast<size_t>(index)));
        }
        // A pad the database does not know and nobody taught yet: the toast offers the learn wizard
        const bool unknown = device.family == "generic" && _service->ControlMap(device.id).empty();
        if (first && unknown)
            emit unknownDeviceConnected(name, QString::fromStdString(device.id));
        emit deviceConnected(name, connector, first && !unknown);
        emit notice(connector.isEmpty() ? tr("%1 connected").arg(name) : tr("%1 connected → %2").arg(name, connector));
    }
    if (!arrived.empty())
        QSettings().setValue("Controllers/SeenDevices", seen);

    // A pad gone while the machine runs: said at once, and the machine paused when the option asks for it
    Emulator* emulator = _binding->emulator();
    for (const auto& [name, isPlayer] : gone)
    {
        if (!isPlayer)
            continue;
        const bool running = emulator != nullptr && !emulator->IsPaused();
        bool paused = false;
        if (running && _pauseOnDisconnect)
        {
            // Applied, or queued behind a running command (it applies when that ends)
            const execution::Outcome outcome =
                emulator->Pause(execution::Requester{execution::Origin::Gui, {}}, "controller disconnected").outcome;
            paused = outcome == execution::Outcome::Applied || outcome == execution::Outcome::Pending;
        }
        if (running)
            emit deviceDisconnected(QString::fromStdString(name), paused);
        emit notice(tr("%1 disconnected").arg(QString::fromStdString(name)));
    }
    publishDevices();  // after Reapply: the context holds the arrived devices
#endif
}

#ifdef ENABLE_CONTROLLERS
namespace
{
StateNode ToStateNode(const JsonValue& value)
{
    switch (value.GetType())
    {
        case JsonValue::Type::Null:
            return {};
        case JsonValue::Type::Bool:
            return StateNode(value.AsBool());
        case JsonValue::Type::Number:
        {
            const double number = value.AsNumber();
            const auto whole = static_cast<int64_t>(number);
            return static_cast<double>(whole) == number ? StateNode(whole) : StateNode(number);
        }
        case JsonValue::Type::String:
            return StateNode(value.AsString());
        case JsonValue::Type::Array:
        {
            StateNode node = StateNode::Array();
            for (const JsonValue& item : value.Items())
                node.push(ToStateNode(item));
            return node;
        }
        case JsonValue::Type::Object:
        {
            StateNode node = StateNode::Object();
            for (const auto& [key, member] : value.GetMembers())
                node.members.emplace_back(key, ToStateNode(member));
            return node;
        }
    }
    return {};
}
}  // namespace

void HostControllers::publishDevices()
{
    // The `controllers.devices` topic (monitoring/hostdevices.h): built again only when a device, a host verb or the
    // status period says so, published only when it changed
    if (_controlOwner == nullptr ||
        !_devicesFeed.Poll(*_controlOwner, _service->Revision(), DevicesFeed::Clock::now()))
        return;
    const JsonValue* devices = _devicesFeed.Value().Find("devices");
    monitoring::HostDevices::Instance().Publish(devices != nullptr ? ToStateNode(*devices) : StateNode::Array(),
                                                _devicesFeed.Revision());
}
#endif

connectorview::Led HostControllers::ConnectorLed() const
{
#ifdef ENABLE_CONTROLLERS
    if (!_service || _binding == nullptr)
        return {};
    EmulatorContext* context = _binding->context();
    ControllerManager* manager = context != nullptr ? context->pControllerManager : nullptr;
    if (manager == nullptr)
        return {};
    const std::vector<Connector> connectors = manager->Connectors();
    std::vector<uint16_t> states;
    for (size_t i = 0; i < connectors.size(); ++i)
        states.push_back(manager->State(i));
    std::map<std::string, QStringList> drivers;
    for (const HostDeviceInfo& device : _service->Router().Devices())
        for (const std::string& connector : _service->Router().Connectors(device.id))
            drivers[connector] << QString::fromStdString(device.name);
    return connectorview::DescribeLed(connectors, states, drivers);
#else
    return {};
#endif
}

bool HostControllers::DebugLayerHeld() const
{
#ifdef ENABLE_CONTROLLERS
    if (!_service)
        return false;
    if (_playersFollow)
        return false;  // the context has the pads in the debugger: no key is held for it
    for (const HostDeviceInfo& device : _service->Router().Devices())
    {
        if (device.id == kKeyboard || _service->Router().Role(device.id) != DeviceRole::Player)
            continue;
        const std::vector<std::string> layers = _service->Router().Layers(device.id);
        if (std::find(layers.begin(), layers.end(), "debug") != layers.end())
            return true;
    }
#endif
    return false;
}

void HostControllers::Reapply()
{
#ifdef ENABLE_CONTROLLERS
    _session->SetDebugLayer(_debugLayer);
    _session->SetPlayersFollow(_playersFollow);
    _session->SetManualProfile(_manualProfile);
    _session->Reapply();  // its `resolved` event says changed()
#endif
}

#ifdef ENABLE_CONTROLLERS
void HostControllers::updateWheelMenu()
{
#ifdef Q_OS_WIN
    // Only the Windows platform's window ids are HWNDs (offscreen hands out its own); a window without a native
    // handle yet is skipped (internalWinId does not create one) and taken once it has one
    std::vector<WheelClaim::Window> windows;
    if (QGuiApplication::platformName() == QLatin1String("windows"))
        for (QWidget* widget : {_mainWindow, _debuggerWindow})
            if (widget != nullptr)
                windows.push_back(static_cast<WheelClaim::Window>(widget->window()->internalWinId()));
    const WheelClaim::Changes changes = _wheelClaim.Update(_wheelConnected, windows);
    for (WheelClaim::Window window : changes.release)
    {
        WheelMenuWindows::Release(_wheelHolds[window]);
        _wheelHolds.erase(window);
    }
    for (WheelClaim::Window window : changes.take)
        _wheelHolds[window] = WheelMenuWindows::Take(reinterpret_cast<void*>(window));
#endif
}

void HostControllers::releaseWheelMenu()
{
    for (WheelClaim::Window window : _wheelClaim.ReleaseAll().release)
        WheelMenuWindows::Release(_wheelHolds[window]);
    _wheelHolds.clear();
}

QString HostControllers::HapticsStatus(const std::string& device) const
{
    QString text;
    if (auto* game = dynamic_cast<const ProfileHaptics*>(_session->HapticFeed().get()))
    {
        text = tr("Profile %1").arg(QString::fromStdString(game->Name()));
        QStringList sources;
        for (const auto& [name, level] : game->SourceLevels())
            sources << QString("%1 %2").arg(QString::fromStdString(name)).arg(level, 0, 'f', 2);
        if (!sources.isEmpty())
            text += "\n" + tr("Sources: %1").arg(sources.join(", "));
    }
    else if (_session->HapticFeed())
        text = tr("From the sound (AY noise / envelope, beeper)");
    else
        text = tr("Off");
    text += "\n" + (_service->Haptics().GateOpen() ? tr("Gate open") : tr("Gate closed (paused, turbo, replay or "
                                                                            "no focus)"));
    if (!device.empty() && _service->HasRumble(device))
    {
        const RumbleLevels levels = _service->Haptics().Written(device);
        text += "\n" + tr("Motors: low %1, high %2, triggers %3 / %4")
                           .arg(levels.low, 0, 'f', 2)
                           .arg(levels.high, 0, 'f', 2)
                           .arg(levels.leftTrigger, 0, 'f', 2)
                           .arg(levels.rightTrigger, 0, 'f', 2);
    }
    return text;
}

QString HostControllers::UserControllersDir()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath("unreal-ng/controllers");
}

QString HostControllers::UserProfileDir()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath("unreal-ng/controllers/profiles");
}

std::string HostControllers::ChoosePlayerConnector(const std::string& device, const std::string& connector,
                                                   std::string& message)
{
    return _session->ChoosePlayerConnector(device, connector, message);
}

void HostControllers::ResetPlayerChoices()
{
    _session->ResetPlayerChoices();
}

std::string HostControllers::PlayerChoice(const std::string& device) const
{
    return _session->PlayerChoice(device);
}

HostReply HostControllers::Host(const HostRequest& request)
{
    return HostInputControl(*_controlOwner).Execute(request);
}

bool HostControllers::KeepAutoDecision(QString& error)
{
    std::string why;
    if (_session->KeepAutoDecision(why))
        return true;
    error = QString::fromStdString(why);
    return false;
}

std::string HostControllers::SetHapticsTrial(const JsonValue& overlay, std::string& message)
{
    return _session->SetHapticsTrial(overlay, message);
}

JsonValue HostControllers::MachineInputs() const
{
    return _session->MachineInputs();
}

#endif

#include "moc_hostcontrollers.cpp"
