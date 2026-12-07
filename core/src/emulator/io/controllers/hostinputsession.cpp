#include "hostinputsession.h"

#ifdef ENABLE_CONTROLLERS

#include <algorithm>
#include <cctype>
#include <filesystem>

#include "3rdparty/message-center/messagecenter.h"
#include "debugger/debugmanager.h"
#include "debugger/markup/memorymarkup.h"
#include "debugger/ttd/timetravelhooks.h"
#include "devicedatabase.h"
#include "emulator/config.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/controllers/controllercontrol.h"
#include "emulator/io/controllers/controllermanager.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/io/keyboard/pckey.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "emulator/ports/deviceaccesswatch.h"
#include "haptics/hapticprofile.h"
#include "profiles/memoryprofilemarkup.h"
#include "router/inputrouter.h"
#include "router/zxkeys.h"

namespace controllers
{

namespace
{
/// A keyboard, a mouse and a control surface (the Surface Dial, `"player": false` in the device database) take no
/// player connector
bool IsPlayer(const HostDeviceInfo& device)
{
    return device.family != "keyboard" && device.family != "mouse" &&
           DeviceDatabase::Active()->ForFamily(device.family, device.layout).player;
}
}  // namespace

HostInputSession::HostInputSession(HostInputService& service, ProfileStore& profiles, ProgramSigner signer,
                                   HostInputSessionEvents events)
    : _service(service), _profiles(profiles), _signer(std::move(signer)), _events(std::move(events))
{
}

HostInputSession::~HostInputSession()
{
    StopObserving();
    Detach();
}

void HostInputSession::notice(const std::string& text) const
{
    if (_events.notice)
        _events.notice(text);
}

void HostInputSession::warning(const std::string& text) const
{
    if (_events.warning)
        _events.warning(text);
}

void HostInputSession::StartObserving(Post post)
{
    StopObserving();
    // The handlers outlive nothing: StopObserving removes them, and a handler already posted checks the post it was
    // made for is still the current one
    _post = std::make_shared<Post>(std::move(post));
    std::weak_ptr<Post> weak = _post;
    MessageCenter& center = MessageCenter::DefaultMessageCenter();
    const auto run = [weak](std::function<void()> task) {
        if (std::shared_ptr<Post> post = weak.lock())
            (*post)([weak, task = std::move(task)] {
                if (!weak.expired())
                    task();
            });
    };
    // The program loaded: its file's hash keys the game profiles, and the auto decision starts again
    _observers.push_back(center.AddObserver(NC_FILE_LOADED, [this, run](int, Message* message) {
        auto* payload = message != nullptr ? dynamic_cast<FileLoadedPayload*>(message->obj) : nullptr;
        if (payload == nullptr || !payload->ok)
            return;
        run([this, id = payload->emulatorId.toString(), path = payload->path] { OnFileLoaded(id, path); });
    }));
    // A program the guest read from a block medium (a NEX started from NextZXOS's Browser): the machine loaded it, so
    // the bytes the core read give the same keys
    _observers.push_back(center.AddObserver(NC_GUEST_PROGRAM, [this, run](int, Message* message) {
        auto* payload = message != nullptr ? dynamic_cast<GuestProgramPayload*>(message->obj) : nullptr;
        if (payload == nullptr || payload->data.empty())
            return;
        run([this, id = payload->emulatorId.toString(), path = payload->path, data = payload->data] {
            OnGuestProgram(id, path, data);
        });
    }));
    // The machine reset: its ROM runs as a new program, so the auto decision starts again with the profile kept
    _observers.push_back(center.AddObserver(NC_SYSTEM_RESET, [this, run](int, Message*) {
        run([this] { OnMachineReset(); });
    }));
    _observers.push_back(center.AddObserver(NC_EXECUTION_BREAKPOINT, [this, run](int, Message* message) {
        auto* payload = message != nullptr ? dynamic_cast<BreakpointTriggeredPayload*>(message->obj) : nullptr;
        if (payload == nullptr || payload->hidden)
            return;
        run([this, id = payload->emulatorId.toString()] { OnBreakpointHit(id); });
    }));
}

void HostInputSession::StopObserving()
{
    if (_observers.empty())
    {
        _post.reset();
        return;
    }
    static const char* const kTopics[] = {NC_FILE_LOADED, NC_GUEST_PROGRAM, NC_SYSTEM_RESET, NC_EXECUTION_BREAKPOINT};
    MessageCenter& center = MessageCenter::DefaultMessageCenter();
    for (size_t i = 0; i < _observers.size() && i < std::size(kTopics); ++i)
        center.RemoveObserverById(kTopics[i], _observers[i]);
    _observers.clear();
    _post.reset();
}

void HostInputSession::Attach(const std::shared_ptr<Emulator>& emulator)
{
    Detach();
    EmulatorContext* context = emulator ? emulator->GetContext() : nullptr;
    if (context == nullptr || context->pControllerManager == nullptr)
        return;
    _attached = emulator;
    context->pControllerManager->SetHostInputSource(_service.SourceFor(emulator->GetId()));
    _service.Router().SetFocus(emulator->GetId());
}

void HostInputSession::Detach()
{
    if (!_attached)
        return;
    EmulatorContext* context = _attached->GetContext();  // lifetime-ok: _attached holds the emulator
    if (context != nullptr && context->pControllerManager != nullptr)
    {
        context->pControllerManager->SetHostInputSource(nullptr);
        context->pControllerManager->SetHapticFeed(nullptr);
    }
    _hapticFeed.reset();
    _hapticsKey.clear();
    _attached.reset();
    _service.Router().SetFocus({});  // a following device drives no machine now: its actions say so
}

void HostInputSession::SetSoundHaptics(bool on)
{
    _soundHaptics = on;
    if (_attached)
        attachHaptics();
}

void HostInputSession::SetSoundHapticsDsp(bool on)
{
    _soundHapticsDsp = on;
    _service.SetHapticsDspDefaults(on);
    if (_attached)
        attachHaptics();  // the key names the filters: the sound feed is made again
}

void HostInputSession::SetDriveHaptics(bool on)
{
    _driveHaptics = on;
    if (_attached)
        attachHaptics();
}

void HostInputSession::SetDriveHapticsAllowed(bool allowed)
{
    _driveHapticsAllowed = allowed;
    if (_attached)
        attachHaptics();
}

void HostInputSession::Reapply()
{
    ProfileContext context;
    context.devices = _service.Router().Devices();
    if (EmulatorContext* ctx = _attached ? _attached->GetContext() : nullptr)
        if (const TMemModel* model = Config::FindModelByEnum(ctx->config.mem_model))
            context.machine = model->ShortName ? model->ShortName : "";
    std::transform(context.machine.begin(), context.machine.end(), context.machine.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    context.signatures = _program.signatures;
    context.fileSha256 = _program.fileSha256;
    context.fileSet = _program.fileSet;
    if (!_manualProfile.empty())
        context.manual = {_manualProfile};
    context.debugLayer = _debugLayer || _playersFollow;
    assignPlayers(context.devices);
    _resolved = _profiles.Apply(_service.Router(), context);
    // The session trial lies over the game haptics of its own program only: another one drops it
    _hapticsUnderTrial = _resolved.haptics;
    const std::string sha = context.fileSha256.empty() ? std::string() : context.fileSha256.front();
    if (!_trial.IsNull() && sha != _trialSha)
        _trial = JsonValue();
    if (!_trial.IsNull())
    {
        JsonValue haptics = OverlayHaptics(_resolved.haptics, _trial);
        HapticProfile check;
        std::string error;
        if (ParseHapticProfile(haptics, check, error))
        {
            _resolved.haptics = std::move(haptics);
            _resolved.hapticsProfile = _resolved.hapticsProfile.empty() ? std::string("session/trial")
                                                                        : _resolved.hapticsProfile + "+trial";
            _resolved.hapticsReason += (_resolved.hapticsReason.empty() ? "" : "; ") + std::string("session trial");
        }
        else
        {
            _trialError = error;
            _trial = JsonValue();
        }
    }
    // The user's drag and drop (the player verb) wins over the machine default and a profile's pin
    for (const HostDeviceInfo& device : context.devices)
        if (const auto choice = _playerChoice.find(device.id); choice != _playerChoice.end())
            _service.Router().SetPlayerConnector(device.id, choice->second);
    _context = context;
    applyConnectorPlans();
    attachHaptics();
    const std::string videoKey = _resolved.video.IsNull() ? std::string()
                                                          : _resolved.videoProfile + ":" + _resolved.video.Dump();
    if (videoKey != _videoKey)
    {
        _videoKey = videoKey;
        if (_events.gameVideoChanged)
            _events.gameVideoChanged();
    }
    applyMemoryProfile();
    for (const std::string& text : _resolved.warnings)
        warning(text);
    if (_events.resolved)
        _events.resolved();
}

void HostInputSession::Poll(bool hostActive)
{
    checkAuto();
    updateHapticsGate(hostActive);
}

/// retro-devices.md §4, the machine default: the n-th pad takes the n-th of next.left, next.right, kempston,
/// sinclair-1, sinclair-2 the machine has with a device; none of them: a cursor joystick on a free keyboard socket
void HostInputSession::assignPlayers(const std::vector<HostDeviceInfo>& devices)
{
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    ControllerManager* manager = context != nullptr ? context->pControllerManager : nullptr;
    if (manager == nullptr)
        return;
    std::vector<std::string> order;
    if (!_autoConnector.empty() && manager->Find(_autoConnector) >= 0)
        order.push_back(_autoConnector);  // the program's choice (port reads) before the machine default
    const std::vector<Connector> connectors = manager->Connectors();
    for (const char* id : {"next.left", "next.right", "kempston", "sinclair-1", "sinclair-2"})
        for (const Connector& connector : connectors)
            if (connector.id == id && connector.device != RetroDeviceKind::None &&
                std::find(order.begin(), order.end(), connector.id) == order.end())
                order.push_back(connector.id);
    for (const Connector& connector : connectors)
        if (connector.kind == ConnectorKind::KeyboardJoystick && connector.device != RetroDeviceKind::None &&
            std::find(order.begin(), order.end(), connector.id) == order.end())
            order.push_back(connector.id);

    const size_t pads = static_cast<size_t>(std::count_if(devices.begin(), devices.end(), IsPlayer));
    if (order.empty() && pads > 0)
    {
        ControllerControl control(context);
        ControllerRequest request{"plug", "auto", "cursor-joystick", {{"async", ""}}};
        const ControllerReply reply = control.Execute(request);
        if (reply.result.Ok())
            order.push_back(reply.connector);
    }
    size_t n = 0;
    for (const HostDeviceInfo& device : devices)
    {
        // A control surface starts as a debugger remote by its family's role (HostInputService, the device
        // database's `role`): its debug profile acts with no layer key
        if (!IsPlayer(device))
            continue;
        _service.Router().SetPlayerConnector(device.id, n < order.size() ? order[n] : std::string{});
        ++n;
    }
}

/// Plug what the resolved profiles' connectors name, where the machine holds something else
void HostInputSession::applyConnectorPlans()
{
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    if (context == nullptr || context->pControllerManager == nullptr || _resolved.connectors.empty())
        return;
    ControllerManager* manager = context->pControllerManager;
    for (const auto& [id, plan] : _resolved.connectors)
    {
        const int index = manager->Find(id);
        if (index < 0)
            continue;
        if (RetroDeviceKindName(manager->At(static_cast<size_t>(index)).device) != plan.device)
        {
            ControllerRequest request{"plug", id, plan.device, {{"async", ""}}};
            for (const auto& [name, value] : plan.options.GetMembers())
                request.options[name] = value.IsString() ? value.AsString()
                                        : value.IsBool() ? std::string(value.AsBool() ? "true" : "false")
                                                         : std::to_string(static_cast<long long>(value.AsNumber()));
            const ControllerReply reply = ControllerControl(context).Execute(request);
            if (!reply.result.Ok())
                warning(id + ": " + reply.result.message);
        }
    }
    // A kept game profile holds the connectors: the port reads decide nothing more for this program
    if (!_autoDone)
    {
        _autoDone = true;
        manager->WatchPortReads(false);
        _autoReport = JsonValue::Object({{"device", JsonValue()},
                                         {"reason", JsonValue::String("the game profile holds the connectors")}});
    }
}

/// The feed for the resolved profiles: a game profile's haptics, else the sound filters when on, else none; the
/// floppy drive over it where allowed
void HostInputSession::attachHaptics()
{
    if (!_attached)
        return;
    EmulatorContext* context = _attached->GetContext();  // lifetime-ok: _attached holds the emulator
    if (context == nullptr || context->pControllerManager == nullptr)
        return;
    HapticProfile profile;
    std::string error;
    const bool game = !_resolved.haptics.IsNull() && ParseHapticProfile(_resolved.haptics, profile, error);
    if (!error.empty())
        warning(_resolved.hapticsProfile + ": " + error);
    const bool drive = _driveHaptics && _driveHapticsAllowed;
    const std::string key = (game ? "profile:" + _resolved.hapticsProfile + ":" + _resolved.haptics.Dump()
                                  : (_soundHaptics ? std::string(_soundHapticsDsp ? "sound+dsp" : "sound")
                                                   : std::string())) +
                            (drive ? "+drive" : "");
    if (key == _hapticsKey && (key.empty() || _hapticFeed))
        return;
    _hapticsKey = key;
    if (game)
        _hapticFeed = _service.HapticFeedFor(_attached->GetId(), profile, _resolved.hapticsProfile);
    else if (_soundHaptics)
        _hapticFeed = _service.HapticFeedFor(_attached->GetId());
    else
        _hapticFeed.reset();
    if (drive)
        _hapticFeed = _service.DriveHapticFeedFor(_attached->GetId(), _hapticFeed);
    context->pControllerManager->SetHapticFeed(_hapticFeed);
}

/// The strongest game match's `memory` section over the attached machine (the markup's profile layer, the label set
/// profile:<id>); another match, or none, takes the previous one back
void HostInputSession::applyMemoryProfile()
{
    if (!_attached)
        return;
    EmulatorContext* context = _attached->GetContext();  // lifetime-ok: _attached holds the emulator
    DebugManager* debug = context ? context->pDebugManager : nullptr;
    markup::MemoryMarkup* markup = debug ? debug->GetMemoryMarkup() : nullptr;
    if (markup == nullptr)
        return;
    const std::string id = _resolved.gameMatches.empty() ? std::string() : _resolved.gameMatches.front().first;
    std::string& applied = _memoryProfiles[_attached->GetId()];
    if (id == applied)
        return;
    if (!applied.empty())
        ClearMemoryProfile(applied, *markup, debug->GetLabelManager());
    applied = id;
    const Profile* profile = id.empty() ? nullptr : _profiles.Find(id);
    if (profile == nullptr || profile->memory.IsNull())
        return;
    MemoryProfile memory;
    std::string error;
    if (!ParseMemoryProfile(profile->memory, memory, error))
    {
        warning(id + ": " + error);
        return;
    }
    std::vector<std::string> warnings;
    const std::string folder = std::filesystem::path(profile->path).parent_path().string();
    ApplyMemoryProfile(memory, id, profile->label, folder, *markup, debug->GetLabelManager(), warnings);
    for (const std::string& text : warnings)
        warning(text);
}

/// H-5: the game's haptics play only while the bound machine runs live at 1x and the application has focus
void HostInputSession::updateHapticsGate(bool hostActive)
{
    Emulator* emulator = _attached.get();
    EmulatorContext* context = emulator != nullptr ? emulator->GetContext() : nullptr;
    bool open = context != nullptr && emulator->IsRunning() && !emulator->IsPaused() && !emulator->IsTurboMode() &&
                hostActive;
    if (open && (context->rzxPlayer != nullptr ||
                 (context->pTimeTravelHooks != nullptr && context->pTimeTravelHooks->OwnsInput())))
        open = false;  // history and RZX replay what was, the haptics stay quiet
    _service.SetHapticsGate(open);
}

/// debug-and-ttd.md §7: a breakpoint hit is one short pulse on every pad with motors (debug layer on)
void HostInputSession::OnBreakpointHit(const std::string& emulatorId)
{
    if (!_debugLayer || !_attached || _attached->GetId() != emulatorId)
        return;
    constexpr uint32_t kPulseMs = 80;
    for (const HostDeviceInfo& device : _service.Router().Devices())
        if (_service.HasRumble(device.id))
            _service.PlayEffect(device.id, {{0.5f, 0.5f, 0.0f, 0.0f}, kPulseMs, true});
}

bool HostInputSession::SignaturesOf(const std::string& path, ProfileContext& context, std::string& error) const
{
    if (!_signer.file)
    {
        error = "no signature hook";
        return false;
    }
    return _signer.file(path, context, error);
}

void HostInputSession::resetAuto(const std::string& rule)
{
    _autoDone = false;
    _keyboardNoticed = false;
    _cardNoticed = false;
    _autoConnector.clear();
    _decision = {};
    if (_attached)
        _service.Router().SetMouseButtons(_attached->GetId(), false);
    _mouseButtonsRule = rule;
    _autoReport = {};
}

void HostInputSession::OnFileLoaded(const std::string& emulatorId, const std::string& path)
{
    if (!_attached || _attached->GetId() != emulatorId)
        return;
    _fileName = std::filesystem::path(path).filename().string();
    std::string error;
    if (!SignaturesOf(path, _program, error))
        warning("signatures of " + path + ": " + error);
    resetAuto("off: the program decides again");  // the new program decides again
    Reapply();
}

void HostInputSession::OnGuestProgram(const std::string& emulatorId, const std::string& path,
                                      const std::vector<uint8_t>& data)
{
    if (!_attached || _attached->GetId() != emulatorId)
        return;
    _fileName = std::filesystem::path(path).filename().string();
    std::string error;
    if (!_signer.bytes || !_signer.bytes(data.data(), data.size(), _fileName, _program, error))
        warning("signatures of " + path + " (read by the guest): " + (_signer.bytes ? error : "no signature hook"));
    resetAuto("off: the program decides again");
    Reapply();
}

void HostInputSession::OnMachineReset()
{
    // The reset carries no instance: the bound one's reset armed its port watch again (Emulator::Reset), another
    // instance's leaves it as it was
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    if (context == nullptr || context->pControllerManager == nullptr ||
        !context->pControllerManager->PortReads().active || !_autoDone)
        return;
    resetAuto("off: the program decides again");  // the ROM decides again
    Reapply();
}

JsonValue HostInputSession::MachineInputs() const
{
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    if (context == nullptr || context->pControllerManager == nullptr)
        return {};
    const ControllerManager* manager = context->pControllerManager;
    const std::string instance = _attached->GetId();
    const InputRouter& router = _service.Router();
    static const std::pair<const char*, uint16_t> kControls[] = {
        {"right", kRight}, {"left", kLeft}, {"down", kDown}, {"up", kUp},
        {"fire", kFire},   {"fire2", kFire2}, {"fire3", kFire3}, {"fire4", kFire4}};
    std::vector<JsonValue> connectors;
    for (size_t index = 0; index < manager->Count(); index++)
    {
        const Connector connector = manager->At(index);
        if (connector.id.empty())
            continue;
        JsonValue value = JsonValue::Object(
            {{"id", JsonValue::String(connector.id)},
             {"device", connector.device == RetroDeviceKind::None
                            ? JsonValue()
                            : JsonValue::String(RetroDeviceKindName(connector.device))},
             {"fixed", JsonValue::Bool(connector.fixed)}});
        if (connector.kind == ConnectorKind::KeyboardJoystick && connector.device != RetroDeviceKind::None)
        {
            JsonValue keys = JsonValue::Object();
            for (const auto& [name, bit] : kControls)
            {
                std::vector<uint8_t> chord;
                for (ZXKeysEnum key : ControllerManager::WiredKeys(connector, bit))
                    chord.push_back(static_cast<uint8_t>(key));
                if (!chord.empty())
                    keys.Set(name, JsonValue::String(ZxChordName(chord)));
            }
            value.Set("keys", std::move(keys));
        }
        connectors.push_back(std::move(value));
    }
    // The recorded reason when it agrees with the router's state (another path may have switched it)
    auto ruleOf = [](bool on, const std::string& rule) {
        return rule.rfind(on ? "on" : "off", 0) == 0 ? rule : std::string(on ? "on" : "off");
    };
    const bool menuKeys = router.MenuKeys(instance);
    const bool mouseButtons = router.MouseButtons(instance);
    return JsonValue::Object(
        {{"instance", JsonValue::String(instance)},
         {"machine", JsonValue::String(_context.machine)},
         {"ps2", JsonValue::Bool(manager->HostKeysReachPs2())},
         {"auto", _autoReport},
         {"menu_keys", JsonValue::Object({{"on", JsonValue::Bool(menuKeys)},
                                          {"rule", JsonValue::String(ruleOf(menuKeys, _menuKeysRule))}})},
         {"mouse_buttons", JsonValue::Object({{"on", JsonValue::Bool(mouseButtons)},
                                              {"rule", JsonValue::String(ruleOf(mouseButtons, _mouseButtonsRule))}})},
         {"connectors", JsonValue::Array(std::move(connectors))}});
}

std::string HostInputSession::ChoosePlayerConnector(const std::string& device, const std::string& connector,
                                                    std::string& message)
{
    const std::vector<HostDeviceInfo> devices = _service.Router().Devices();
    const auto info = std::find_if(devices.begin(), devices.end(),
                                   [&device](const HostDeviceInfo& known) { return known.id == device; });
    if (info == devices.end())
    {
        message = "no connected host device '" + device + "' (devices lists them)";
        return "unknown-device";
    }
    if (!IsPlayer(*info))
    {
        message = info->name + " takes no player connector: its bindings name their targets";
        return "bad-request";
    }
    if (connector.empty())
    {
        _playerChoice.erase(device);
        Reapply();
        return {};
    }
    if (connector == "none")
    {
        // Unplugged by hand (a cord dragged off its connector): the device drives no player connector
        _playerChoice[device].clear();
        Reapply();
        return {};
    }
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    ControllerManager* manager = context != nullptr ? context->pControllerManager : nullptr;
    if (manager == nullptr)
    {
        message = "no machine is bound: start one first";
        return "unavailable";
    }
    const int index = manager->Find(connector);
    if (index < 0)
    {
        message = "no connector '" + connector + "' on this machine (list names them)";
        return "bad-request";
    }
    const Connector found = manager->At(static_cast<size_t>(index));
    if (found.device == RetroDeviceKind::None)
    {
        message = found.id + " holds no device: plug one first (plug " + found.id + " kempston-joystick)";
        return "bad-request";
    }
    _playerChoice[device] = found.id;
    Reapply();
    return {};
}

std::string HostInputSession::PlayerChoice(const std::string& device) const
{
    const auto it = _playerChoice.find(device);
    if (it == _playerChoice.end())
        return {};
    return it->second.empty() ? std::string("none") : it->second;
}

void HostInputSession::ResetPlayerChoices()
{
    _playerChoice.clear();
    Reapply();
}

std::string HostInputSession::SetHapticsTrial(const JsonValue& overlay, std::string& message)
{
    if (!_attached)
    {
        message = "no emulator instance to try the haptics on";
        return "unavailable";
    }
    const JsonValue previous = _trial;
    const std::string previousSha = _trialSha;
    _trial = overlay;
    _trialSha = _program.fileSha256.empty() ? std::string() : _program.fileSha256.front();
    _trialError.clear();
    Reapply();
    if (_trialError.empty())
        return {};
    message = _trialError;
    _trial = previous;
    _trialSha = previousSha;
    Reapply();
    return "bad-request";
}

bool HostInputSession::SaveUserProfile(Profile profile, std::string& error)
{
    // Validate through the same reader the files go through
    Profile checked;
    const std::string text = ProfileStore::Dump(profile);
    if (!ParseProfile(text, checked, error) || !ProfileStore::Save(checked, _userProfileDir, error))
        return false;
    checked.scope = ProfileScope::User;
    if (!_profiles.Add(checked, error))
        return false;
    Reapply();
    return true;
}

bool HostInputSession::KeepAutoDecision(std::string& error)
{
    if (_program.fileSha256.empty() || _autoConnector.empty())
    {
        error = "Nothing to keep: no program loaded from a file, or no automatic choice";
        return false;
    }
    // Keyed by the signatures (D7): the content one finds the program re-packed or renamed, the file set after saves,
    // the file hash as before (and as the profiles of older versions did)
    std::string content;
    for (const std::string& signature : _program.signatures)
        if (signature.rfind("file:", 0) != 0)
            content = signature;
    const std::string& sha = _program.fileSha256.front();
    const std::string key = content.empty() ? sha : content.substr(content.rfind(':') + 1);
    Profile profile;
    profile.kind = ProfileKind::Play;
    profile.scope = ProfileScope::User;
    profile.id = "user/game-" + key.substr(0, 16);
    profile.label = _fileName;
    profile.fileSha256 = {sha};
    if (!content.empty())
        profile.signatures = {content};
    profile.fileSet = _program.fileSet;
    profile.options = JsonValue::Object();
    ConnectorPlan plan;
    plan.device = _decision.device;
    plan.options = JsonValue::Object();
    if (!_decision.option.empty())
        plan.options.Set(_decision.option, JsonValue::String(_decision.optionValue));
    profile.connectors[_autoConnector] = plan;
    profile.players = {{"auto:1", _autoConnector}};
    return SaveUserProfile(std::move(profile), error);
}

markup::Reply HostInputSession::SaveMarkup(Emulator& emulator, const markup::SaveRequest& request)
{
    markup::Reply reply;
    auto refuse = [&reply](markup::Error error, const std::string& message) {
        reply.error = error;
        reply.message = message;
        return reply;
    };
    if (!_attached || _attached.get() != &emulator)
        return refuse(markup::Error::Conflict, "the software profiles follow the machine the window shows; this one "
                                               "is not it (select it in the window first)");
    std::string id = request.profile;
    if (id.empty())
        id = _memoryProfiles[emulator.GetId()];
    Profile profile;
    bool created = false;
    if (!id.empty())
    {
        if (_profiles.Find(id) == nullptr)
        {
            // A shipped game profile is parsed when something names it
            ProfileContext named;
            named.manual = {id};
            std::vector<std::string> errors;
            _profiles.LoadGamesFor(named, errors);
        }
        const Profile* found = _profiles.Find(id);
        if (found == nullptr)
            return refuse(markup::Error::NotFound, "no software profile '" + id + "'");
        profile = *found;
    }
    else
    {
        if (_program.fileSha256.empty())
            return refuse(markup::Error::Conflict, "no profile matches and no program was loaded from a file to key a "
                                                   "new one: name a profile (profile=<id>)");
        // Keyed as KeepAutoDecision keys a kept choice: the content signature, else the file hash
        std::string content;
        for (const std::string& signature : _program.signatures)
            if (signature.rfind("file:", 0) != 0)
                content = signature;
        const std::string& sha = _program.fileSha256.front();
        const std::string key = content.empty() ? sha : content.substr(content.rfind(':') + 1);
        id = "user/game-" + key.substr(0, 16);
        if (const Profile* found = _profiles.Find(id))
            profile = *found;
        else
        {
            profile.kind = ProfileKind::Play;
            profile.id = id;
            profile.label = _fileName;
            profile.fileSha256 = {sha};
            if (!content.empty())
                profile.signatures = {content};
            profile.fileSet = _program.fileSet;
            profile.options = JsonValue::Object();
            created = true;
        }
    }
    MemoryProfile memory;
    std::string error;
    if (!profile.memory.IsNull() && !ParseMemoryProfile(profile.memory, memory, error))
        return refuse(markup::Error::Conflict, id + ": its memory section does not read (" + error + "): fix the "
                                               "file first");
    const MemoryProfileMerge merge = MergeIntoMemoryProfile(request.user, request.analysis, memory);
    profile.memory = MemoryProfileToJson(memory);
    profile.scope = ProfileScope::User;
    // Laid over again from the file written, even when the same profile was the applied one
    _memoryProfiles[emulator.GetId()].clear();
    if (EmulatorContext* context = emulator.GetContext())  // lifetime-ok: the caller holds the emulator
        if (DebugManager* debug = context->pDebugManager)
            if (markup::MemoryMarkup* markup = debug->GetMemoryMarkup())
                markup->ClearLayer(markup::Layer::Profile);
    if (!SaveUserProfile(profile, error))
        return refuse(markup::Error::Conflict, id + ": " + error);
    const Profile* saved = _profiles.Find(id);
    reply.body["profile"] = id;
    const std::string path =
        saved != nullptr && !saved->path.empty() ? saved->path : ProfileStore::SavePath(profile, _userProfileDir);
    reply.body["path"] = path;
    reply.body["created"] = created;
    reply.body["regions"] = static_cast<uint64_t>(memory.regions.size());
    reply.body["comments"] = static_cast<uint64_t>(memory.comments.size());
    reply.body["added_regions"] = static_cast<uint64_t>(merge.regions);
    reply.body["added_comments"] = static_cast<uint64_t>(merge.comments);
    reply.body["skipped"] = static_cast<uint64_t>(merge.skipped);
    reply.body["applied"] = _memoryProfiles[emulator.GetId()] == id;
    std::string text = (created ? "Created " : "Saved to ") + id + " (" + path + "): " +
                       std::to_string(merge.regions) + " region(s), " + std::to_string(merge.comments) +
                       " comment(s) added; the section holds " + std::to_string(memory.regions.size()) +
                       " region(s), " + std::to_string(memory.comments.size()) + " comment(s)";
    if (merge.skipped > 0)
        text += "; " + std::to_string(merge.skipped) + " on a cache page skipped (a profile names RAM, ROM or the CPU)";
    if (_memoryProfiles[emulator.GetId()] != id)
        text += "; another profile matches this program more strongly, so " + id + " does not lie over the machine";
    reply.text = text;
    return reply;
}

void HostInputSession::checkAuto()
{
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    if (context == nullptr || context->pControllerManager == nullptr)
        return;
    ControllerManager* manager = context->pControllerManager;
    const DeviceAccessEvidence evidence = manager->PortReads();
    const std::string instance = _attached->GetId();
    InputRouter& router = _service.Router();
    if (!evidence.active)
    {
        // Menu keys keep the watch on: a program started from the menu (TR-DOS, the 128K menu's Tape Loader) turns
        // them off once it stops reading the whole keyboard. A new window decides nothing for its first frames
        if (router.MenuKeys(instance))
            manager->WatchPortReads(true);
        return;
    }
    const AutoDecision decision = DecideAuto(evidence);
    // A program that takes the PC keys from the machine's PS/2 controller (Wild Commander pops the ZX-Evo AVR's log
    // through #BFF7) reads the keyboard too, though no half-row: read since the last poll, with no joystick decided
    bool keyBuffer = false;
    if (IPs2KeySink* sink = context->pKeyboard != nullptr ? context->pKeyboard->GetPs2Sink() : nullptr)
    {
        const uint64_t reads = sink->KeyBufferReads();
        keyBuffer = reads != _keyBufferReads && _keyBufferReads != 0 && !decision.decisive;
        _keyBufferReads = reads;
    }
    // A pointer menu reads the mouse and the whole keyboard (the ZX-Evo service ROM): the mouse decides, the pad's
    // directions still move its cursor (decision.keyboardScan)
    const bool keyScan = decision.keyboard || decision.keyboardScan || keyBuffer;
    // The pad drives a menu with the cursor keys while the program reads the whole keyboard (the 128K menu, BASIC, a
    // text prompt), over the rolling window, whatever the auto plug decided before. On at once; off only after a whole
    // window without the key scan, and until then no joystick is plugged (a reset's first moments look like one)
    if (evidence.window >= DeviceAccessWatch::kWindow)
    {
        const bool menuKeys = router.MenuKeys(instance);
        const auto frame = static_cast<int64_t>(evidence.framesObserved);
        if (keyScan)
        {
            _keyScanLostAt = -1;
            _menuKeysRule = decision.keyboard       ? "on: the program scans the whole keyboard"
                            : decision.keyboardScan ? "on: a pointer menu scans the whole keyboard beside the " +
                                                          decision.label
                                                    : "on: the program reads the PS/2 controller's keys";
            if (!menuKeys)
            {
                router.SetMenuKeys(instance, true);
                if (_events.menuKeysChanged)
                    _events.menuKeysChanged(true);
            }
        }
        else if (menuKeys)
        {
            if (_keyScanLostAt < 0 || frame < _keyScanLostAt)  // a new watch counts from 0 again
                _keyScanLostAt = frame;
            if (frame - _keyScanLostAt < static_cast<int64_t>(DeviceAccessWatch::kWindow))
                return;
            _keyScanLostAt = -1;
            _menuKeysRule = "off: the program stopped scanning the whole keyboard";
            router.SetMenuKeys(instance, false);
            if (_events.menuKeysChanged)
                _events.menuKeysChanged(false);
        }
    }
    if (_autoDone)
        return;
    if (decision.keyboard)
    {
        // A menu or a text prompt reads every key: say so once and keep watching, the joystick comes later
        if (!_keyboardNoticed)
        {
            _keyboardNoticed = true;
            notice("This program reads the whole keyboard");
        }
        return;
    }
    if (!decision.decisive)
    {
        // Reads of a port nothing on the machine answers (#1F on a bare 48K): name the card once, fit nothing (a
        // card restarts the machine) and keep watching
        if (!decision.card.empty() && !_cardNoticed)
        {
            _cardNoticed = true;
            notice(decision.hint);
        }
        return;
    }
    applyAuto(decision);
}

void HostInputSession::applyAuto(const AutoDecision& chosen)
{
    EmulatorContext* context = _attached ? _attached->GetContext() : nullptr;
    ControllerManager* manager = context != nullptr ? context->pControllerManager : nullptr;
    if (manager == nullptr)
        return;
    AutoDecision decision = chosen;
    // The game's profile knows the keys of its QAOP-style joystick (its fire key may be M)
    if (decision.device == "keys-joystick" && !_resolved.joystickKeys.empty())
        decision.optionValue = _resolved.joystickKeys;
    _autoDone = true;
    manager->WatchPortReads(false);
    if (decision.device == "kempston-mouse" || decision.device == "amx-mouse")
    {
        // The pad's fire buttons click: the pointer moves with the trackpad or the stick already
        _service.Router().SetMouseButtons(_attached->GetId(), true);
        _mouseButtonsRule = "on: the auto decision " + decision.label + " (" + decision.reason + ")";
        _autoReport = JsonValue::Object({{"device", JsonValue::String(decision.device)},
                                         {"label", JsonValue::String(decision.label)},
                                         {"connector", JsonValue()},
                                         {"reason", JsonValue::String(decision.reason)}});
        notice("This program reads the " + decision.label + " (" + decision.reason + ")");
        return;
    }
    std::string connector = decision.connector;
    if (connector.empty())
    {
        // The machine's connector for the reads the decision rests on: `kempston` on a Pentagon, `next.left` on a
        // Next; a fixed one carries the board's device (the Next's MD pad), which the profile then binds
        if (const int found = manager->FindForInput(decision.input, decision.source); found >= 0)
        {
            const Connector fitted = manager->At(static_cast<size_t>(found));
            connector = fitted.id;
            if (fitted.fixed)
                decision.device = RetroDeviceKindName(fitted.device);
        }
    }
    else if (manager->Find(connector) < 0)
    {
        return;  // the machine has no such connector: the default stays
    }
    if (connector.empty())
    {
        // No connector of the machine answers those reads: plug the device where one takes it (the refusal names
        // what is missing, such as a Kempston card on a bare 48K)
        ControllerRequest request{"plug", "auto", decision.device, {{"async", ""}}};
        if (!decision.option.empty())
            request.options[decision.option] = decision.optionValue;
        const ControllerReply reply = ControllerControl(context).Execute(request);
        if (!reply.result.Ok())
        {
            notice(decision.label + ": " + reply.result.message);
            return;
        }
        connector = reply.connector;
    }
    _decision = decision;
    _autoConnector = connector;
    _autoReport = JsonValue::Object({{"device", JsonValue::String(decision.device)},
                                     {"label", JsonValue::String(decision.label)},
                                     {"connector", JsonValue::String(connector)},
                                     {"reason", JsonValue::String(decision.reason)}});
    Reapply();
    if (_events.autoDecided)
        _events.autoDecided(decision.label + " on " + connector + " (port reads: " + decision.reason + ")");
}

void HostInputSessionOwner::SetManualProfile(const std::string& id)
{
    if (_hooks.setManualProfile)
    {
        _hooks.setManualProfile(id);
        return;
    }
    if (id == _session.ManualProfile())
        return;
    _session.SetManualProfile(id);
    _session.Reapply();
}

void HostInputSessionOwner::Reapply()
{
    if (_hooks.reapply)
        _hooks.reapply();
    else
        _session.Reapply();
}

}  // namespace controllers

#endif  // ENABLE_CONTROLLERS
