/// @file inputrouter_test.cpp
/// @brief The controllers library's router (mapping-and-profiles.md §1-§3): bindings to retro targets, OR-lists,
/// sticks and the D-pad, turbo in emulated frames, roles, instance assignment, the `auto` connector (C2a); layers,
/// layer keys, chords, key / macro / mouse / action targets, consume (C2b).
/// No machine: the router is sampled directly, as a ControllerManager samples it at each frame boundary.

#include "router/inputrouter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "_helpers/testwaithelper.h"
#include "clientqueue.h"
#include "fake/fakebackend.h"
#include "hostinputservice.h"
#include "router/zxkeys.h"

using namespace controllers;

namespace
{
const HostDeviceInfo kPad{"fake:1", "Pad 1", "xbox", {}, {}};
const HostDeviceInfo kPad2{"fake:2", "Pad 2", "playstation", {}, {}};

Binding Bind(std::vector<std::string> sources, const std::string& target, BindingOptions options = {})
{
    Binding binding;
    binding.sources = std::move(sources);
    std::string error;
    EXPECT_TRUE(ParseRetroTarget(target, binding.target, error)) << error;
    binding.options = options;
    return binding;
}

Binding To(std::vector<std::string> sources, const Target& target, const std::string& layer = kPlayLayer)
{
    Binding binding;
    binding.sources = std::move(sources);
    binding.target = target;
    binding.layer = layer;
    return binding;
}

Target Layer(const std::string& layer, const std::string& mode = "hold")
{
    Target target;
    std::string error;
    EXPECT_TRUE(ParseLayerTarget(layer, mode, target, error)) << error;
    return target;
}

Target Keys(const std::string& keys)
{
    Target target;
    std::string error;
    EXPECT_TRUE(ParseKeysTarget(keys, target, error)) << error;
    return target;
}

Target Mouse(const std::string& control, float scale = 8.0f)
{
    Target target;
    std::string error;
    EXPECT_TRUE(ParseMouseTarget(control, scale, target, error)) << error;
    return target;
}

Target Retro(const std::string& text)
{
    Target target;
    std::string error;
    EXPECT_TRUE(ParseRetroTarget(text, target, error)) << error;
    return target;
}

class InputRouter_Test : public ::testing::Test
{
protected:
    InputRouter _router;
    uint64_t _frame = 100;
    uint64_t _now = 1'000'000'000;  ///< the router's host clock, ns
    HostSample _last;               ///< the last Sample()
    std::vector<ActionEvent> _actions;

    void SetUp() override
    {
        _router.SetClock([this] { return _now; });
        _router.SetActionSink([this](const ActionEvent& action) { _actions.push_back(action); });
    }

    void AdvanceMs(uint64_t ms)
    {
        _now += ms * 1'000'000;
    }

    void SetBindings(const std::vector<Binding>& bindings, const std::string& scope = {})
    {
        std::string error;
        ASSERT_TRUE(_router.SetBindings(scope, bindings, error)) << error;
    }

    void Set(const HostDeviceId& device, const std::string& control, float value)
    {
        _router.OnControl({device, control, value, 0});
    }

    /// One frame boundary of @p instance: connector -> mask (absent = not sampled)
    std::map<std::string, uint16_t> Sample(const std::string& instance = "emu-1")
    {
        _last.Clear();
        _router.Sample(instance, _frame++, _last);
        std::map<std::string, uint16_t> masks;
        for (const ConnectorSample& sample : _last.connectors)
            masks[sample.connector] = sample.mask;
        return masks;
    }

    uint16_t Kempston(const std::string& instance = "emu-1")
    {
        const auto masks = Sample(instance);
        const auto it = masks.find("kempston");
        return it == masks.end() ? uint16_t{0xFFFF} : it->second;
    }
};
}  // namespace

TEST_F(InputRouter_Test, Router_OrListSticksAndDpad)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south", "key.space"}, "kempston:fire"), Bind({"dpad.*", "lstick"}, "kempston:dpad"),
                 Bind({"lstick.left"}, "kempston:fire2")});

    EXPECT_TRUE(Sample().empty()) << "nothing held: nothing sampled";
    Set("fake:1", "key.space", 1);
    EXPECT_EQ(Kempston(), kFire) << "either member of the OR-list";
    Set("fake:1", "south", 1);
    Set("fake:1", "key.space", 0);
    EXPECT_EQ(Kempston(), kFire);
    Set("fake:1", "south", 0);
    EXPECT_EQ(Kempston(), 0) << "a release is sampled once";
    EXPECT_TRUE(Sample().empty()) << "then the connector is left alone";

    Set("fake:1", "dpad.up", 1);
    Set("fake:1", "lstick.x", 1);
    EXPECT_EQ(Kempston(), kUp | kRight) << "the D-pad and the stick keep their directions";
    Set("fake:1", "dpad.up", 0);
    Set("fake:1", "lstick.x", -1);
    EXPECT_EQ(Kempston(), kLeft | kFire2) << "lstick.left drives its own target too";
}

TEST_F(InputRouter_Test, Router_ShortPressReachesOneFrame)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "kempston:fire")});
    Set("fake:1", "south", 1);
    Set("fake:1", "south", 0);
    EXPECT_EQ(Kempston(), kFire) << "pressed and released between two frames: the game still sees it";
    EXPECT_EQ(Kempston(), 0);
}

/// testing.md Autofire_EmulatedFrames: on 2 / off 2 gives 1100 1100 in frame samples, whatever the host timing
TEST_F(InputRouter_Test, Autofire_EmulatedFrames)
{
    _router.OnDeviceAdded(kPad);
    BindingOptions turbo;
    turbo.turbo = Turbo::Classic;
    SetBindings({Bind({"rt.click"}, "kempston:fire", turbo)});
    Set("fake:1", "rt", 0.9f);
    std::string pattern;
    for (int i = 0; i < 8; i++)
        pattern += Kempston() == kFire ? '1' : '0';
    EXPECT_EQ(pattern, "11001100") << "an off frame after an on frame is a zero sample, then nothing";
    Set("fake:1", "rt", 0.0f);
    EXPECT_TRUE(Sample().empty()) << "released in an off phase: nothing left to release";
}

TEST_F(InputRouter_Test, Turbo_BurstToggleHoldAndTap)
{
    _router.OnDeviceAdded(kPad);
    BindingOptions burst;
    burst.turbo = Turbo::Burst;
    burst.count = 2;
    burst.on = burst.off = 1;
    BindingOptions toggle;
    toggle.turbo = Turbo::Toggle;
    toggle.on = toggle.off = 1;
    BindingOptions hold;
    hold.turbo = Turbo::Hold;
    BindingOptions tap;
    tap.press = PressMode::Tap;
    tap.frames = 3;
    SetBindings({Bind({"south"}, "kempston:fire", burst), Bind({"east"}, "kempston:fire2", toggle),
                 Bind({"west"}, "kempston:fire3", hold), Bind({"north"}, "kempston:fire4", tap)});

    auto run = [&](uint16_t bit, int frames) {
        std::string pattern;
        for (int i = 0; i < frames; i++)
        {
            const uint16_t mask = Kempston();
            pattern += mask != 0xFFFF && (mask & bit) ? '1' : '0';
        }
        return pattern;
    };

    Set("fake:1", "south", 1);
    Set("fake:1", "south", 0);
    EXPECT_EQ(run(kFire, 6), "101000") << "a burst of two, the button already released";

    Set("fake:1", "east", 1);
    Set("fake:1", "east", 0);
    EXPECT_EQ(run(kFire2, 4), "1010") << "toggle: pulsing after one press";
    Set("fake:1", "east", 1);
    EXPECT_EQ(run(kFire2, 3), "000") << "the next press stops it";
    Set("fake:1", "east", 0);

    Set("fake:1", "west", 1);
    Set("fake:1", "west", 0);
    EXPECT_EQ(run(kFire3, 3), "111") << "autohold";
    Set("fake:1", "west", 1);
    Set("fake:1", "west", 0);
    EXPECT_EQ(run(kFire3, 2), "00");

    Set("fake:1", "north", 1);
    EXPECT_EQ(run(kFire4, 5), "11100") << "a tap is its frames however long the button is held";
}

TEST_F(InputRouter_Test, Roles_InstancesAndTheAutoConnector)
{
    _router.OnDeviceAdded(kPad);
    _router.OnDeviceAdded(kPad2);
    SetBindings({Bind({"south"}, "auto:fire")});
    Set("fake:1", "south", 1);
    Set("fake:2", "south", 1);
    EXPECT_TRUE(Sample().empty()) << "auto: no player connector yet";

    _router.SetPlayerConnector("fake:1", "kempston");
    _router.SetPlayerConnector("fake:2", "sinclair-1");
    auto masks = Sample();
    EXPECT_EQ(masks["kempston"], kFire);
    EXPECT_EQ(masks["sinclair-1"], kFire);

    _router.SetRole("fake:2", DeviceRole::Disabled);
    masks = Sample();
    EXPECT_EQ(masks.count("kempston"), 1u);
    EXPECT_EQ(masks["sinclair-1"], 0) << "a disabled device reaches nothing";

    // Follow focus: only the focused instance; pinned: only its instance; all: every one
    _router.SetRole("fake:2", DeviceRole::Player);
    _router.SetFocus("emu-1");
    EXPECT_EQ(Kempston("emu-2"), 0xFFFF);
    _router.SetInstanceMode("fake:1", InstanceMode::Pinned, "emu-2");
    EXPECT_EQ(Kempston("emu-2"), kFire);
    EXPECT_EQ(Sample("emu-1").count("kempston"), 1u) << "emu-1 had it held: one release";
    EXPECT_EQ(Sample("emu-1").count("kempston"), 0u);
    _router.SetInstanceMode("fake:1", InstanceMode::All);
    EXPECT_EQ(Kempston("emu-1"), kFire);
    EXPECT_EQ(Kempston("emu-3"), kFire);
}

TEST_F(InputRouter_Test, MenuKeys_AutoTargetsHoldTheCursorKeysWhileTheProgramReadsTheKeyboard)
{
    // The 128K menu and BASIC read the keyboard, not a joystick: with menu keys on, a pad's `auto:` directions hold
    // CAPS SHIFT with 5 6 7 8 and its fire ENTER, besides the player's connector; a fixed connector's binding does not
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"dpad.*"}, "auto:dpad"), Bind({"south"}, "auto:fire"), Bind({"east"}, "kempston:fire2")});
    _router.SetPlayerConnector("fake:1", "kempston");
    auto keysOf = [](const char* name) {
        std::vector<uint8_t> keys;
        EXPECT_TRUE(ZxKeysFromName(name, keys));
        std::sort(keys.begin(), keys.end());
        return keys;
    };
    auto held = [this] {
        std::vector<uint8_t> keys = _last.keys;
        std::sort(keys.begin(), keys.end());
        return keys;
    };

    Set("fake:1", "dpad.down", 1);
    EXPECT_EQ(Kempston(), kDown);
    EXPECT_TRUE(_last.keys.empty()) << "menu keys off: the joystick alone";

    _router.SetMenuKeys("emu-1", true);
    EXPECT_TRUE(_router.MenuKeys("emu-1"));
    EXPECT_FALSE(_router.MenuKeys("emu-2")) << "per instance";
    EXPECT_EQ(Kempston(), kDown) << "the joystick still sees it";
    EXPECT_EQ(held(), keysOf("down")) << "CAPS SHIFT + 6";
    Set("fake:1", "dpad.down", 0);
    Set("fake:1", "dpad.up", 1);
    Sample();
    EXPECT_EQ(held(), keysOf("up"));
    Set("fake:1", "dpad.up", 0);
    Set("fake:1", "south", 1);
    Sample();
    EXPECT_EQ(held(), keysOf("enter")) << "fire selects";
    Set("fake:1", "south", 0);
    Set("fake:1", "east", 1);
    Sample();
    EXPECT_TRUE(_last.keys.empty()) << "a fixed connector's binding holds no menu key";

    _router.SetMenuKeys("emu-1", false);
    Set("fake:1", "east", 0);
    Set("fake:1", "dpad.left", 1);
    Sample();
    EXPECT_TRUE(_last.keys.empty());
}

TEST_F(InputRouter_Test, MouseButtons_AutoFireClicksTheLeftButtonAsHeld)
{
    // A program reading a mouse (the ZiFi client): the pad's fire buttons are its left button, held as long as the
    // control is, not in the turbo's pulses; a fixed connector's fire clicks nothing
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "auto:fire"), To({"rt.click"}, Retro("auto:fire")), Bind({"east"}, "kempston:fire2")});
    _router.SetPlayerConnector("fake:1", "kempston");
    Set("fake:1", "south", 1);
    Sample();
    EXPECT_EQ(_last.mouse.buttons, 0) << "mouse buttons off: the joystick alone";

    _router.SetMouseButtons("emu-1", true);
    EXPECT_TRUE(_router.MouseButtons("emu-1"));
    EXPECT_FALSE(_router.MouseButtons("emu-2")) << "per instance";
    Sample();
    EXPECT_EQ(_last.mouse.buttons, 0x01) << "A clicks the left button";
    Sample();
    EXPECT_EQ(_last.mouse.buttons, 0x01) << "held";
    Set("fake:1", "south", 0);
    Sample();
    EXPECT_EQ(_last.mouse.buttons, 0);
    Set("fake:1", "east", 1);
    Sample();
    EXPECT_EQ(_last.mouse.buttons, 0) << "a fixed connector's fire clicks nothing";

    _router.SetMouseButtons("emu-1", false);
    Set("fake:1", "east", 0);
    Set("fake:1", "south", 1);
    Sample();
    EXPECT_EQ(_last.mouse.buttons, 0);
}

TEST_F(InputRouter_Test, MenuKeys_WithMouseButtonsFireClicksAndTheDirectionsMoveTheCursor)
{
    // A pointer menu reads the mouse and the whole keyboard (the ZX-Evo service ROM): the directions hold the cursor
    // keys, fire clicks the left button and holds no ENTER (one press is not a click and a selection at once)
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"dpad.*"}, "auto:dpad"), Bind({"south"}, "auto:fire")});
    _router.SetPlayerConnector("fake:1", "kempston");
    _router.SetMenuKeys("emu-1", true);
    _router.SetMouseButtons("emu-1", true);
    std::vector<uint8_t> down;
    ASSERT_TRUE(ZxKeysFromName("down", down));
    std::sort(down.begin(), down.end());

    Set("fake:1", "dpad.down", 1);
    Sample();
    std::vector<uint8_t> held = _last.keys;
    std::sort(held.begin(), held.end());
    EXPECT_EQ(held, down) << "CAPS SHIFT + 6 moves the cursor";
    Set("fake:1", "dpad.down", 0);
    Set("fake:1", "south", 1);
    Sample();
    EXPECT_TRUE(_last.keys.empty()) << "fire holds no ENTER";
    EXPECT_EQ(_last.mouse.buttons, 0x01) << "fire clicks";

    _router.SetMouseButtons("emu-1", false);
    Sample();
    std::vector<uint8_t> enter;
    ASSERT_TRUE(ZxKeysFromName("enter", enter));
    EXPECT_EQ(_last.keys, enter) << "no mouse: fire selects with ENTER again";
}

TEST_F(InputRouter_Test, MenuKeys_ReplaceAKeyboardJoystickOfThePlayer)
{
    // A game profile kept a Sinclair joystick on keyjoy.1; after a reset the 128K menu reads the keyboard: the
    // digits held with the cursor keys would be two keys at once, so the menu keys alone are held
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"dpad.*"}, "auto:dpad")});
    _router.SetPlayerConnector("fake:1", "keyjoy.1");
    Set("fake:1", "dpad.down", 1);
    auto masks = Sample();
    ASSERT_TRUE(masks.count("keyjoy.1") != 0);
    EXPECT_EQ(masks["keyjoy.1"], kDown) << "menu keys off: the joystick";

    _router.SetMenuKeys("emu-1", true);
    masks = Sample();
    EXPECT_EQ(masks.count("keyjoy.1") != 0 ? masks["keyjoy.1"] : 0, 0) << "menu keys on: no digit of the keyboard joystick";
    std::vector<uint8_t> keys;
    ASSERT_TRUE(ZxKeysFromName("down", keys));
    std::sort(keys.begin(), keys.end());
    std::vector<uint8_t> held = _last.keys;
    std::sort(held.begin(), held.end());
    EXPECT_EQ(held, keys);
}

TEST_F(InputRouter_Test, Connectors_ThePatchCordsOfADevice)
{
    // The dialog's cords (ui-ux.md §2.3): the connectors a player's bindings drive, `auto` as its player connector,
    // each once; the debug layer and the non-retro targets draw none
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "auto:fire"), Bind({"dpad.*"}, "auto:dpad"), Bind({"east"}, "sinclair-1:fire"),
                 To({"north"}, Keys("SPACE")), To({"west"}, Retro("keyjoy.1:fire"), kDebugLayer)});
    EXPECT_EQ(_router.Connectors("fake:1"), std::vector<std::string>{"sinclair-1"}) << "no player connector yet";
    _router.SetPlayerConnector("fake:1", "kempston");
    EXPECT_EQ(_router.PlayerConnector("fake:1"), "kempston");
    EXPECT_EQ(_router.Connectors("fake:1"), (std::vector<std::string>{"kempston", "sinclair-1"}));
    _router.SetRole("fake:1", DeviceRole::DebuggerRemote);
    EXPECT_TRUE(_router.Connectors("fake:1").empty()) << "a debugger remote reaches no connector";
    EXPECT_TRUE(_router.Connectors("fake:9").empty()) << "an unknown device";
}

TEST_F(InputRouter_Test, Analog_TheOptionsTheBindingUpReadsAControlWith)
{
    // The test panel's thresholds (ui-ux.md §3.4): the profile's analog overrides of the binding that reads the stick
    // or the trigger now, the defaults where none does
    _router.OnDeviceAdded(kPad);
    BindingOptions wide;
    wide.analog.deadzone = 0.3f;
    wide.analog.on = 0.6f;
    BindingOptions hair;
    hair.analog.triggerClick = 0.2f;
    SetBindings({Bind({"lstick"}, "kempston:dpad", wide), Bind({"rt"}, "kempston:fire", hair)});
    AnalogOptions options;
    ASSERT_TRUE(_router.Analog("fake:1", "lstick", options));
    EXPECT_FLOAT_EQ(options.deadzone, 0.3f);
    EXPECT_FLOAT_EQ(options.on, 0.6f);
    ASSERT_TRUE(_router.Analog("fake:1", "rt", options));
    EXPECT_FLOAT_EQ(options.triggerClick, 0.2f);
    EXPECT_FALSE(_router.Analog("fake:1", "rstick", options)) << "nothing reads it";
    EXPECT_FLOAT_EQ(options.deadzone, AnalogOptions{}.deadzone) << "the defaults";
    EXPECT_FALSE(_router.Analog("fake:9", "lstick", options));
}

TEST_F(InputRouter_Test, Scopes_DeviceBeatsFamilyBeatsGlobal)
{
    _router.OnDeviceAdded(kPad);
    _router.OnDeviceAdded(kPad2);
    SetBindings({Bind({"south"}, "kempston:fire")});
    SetBindings({Bind({"south"}, "kempston:fire2")}, "family:xbox");
    SetBindings({Bind({"south"}, "kempston:fire3")}, "fake:2");
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire2) << "the Xbox family's bindings";
    Set("fake:1", "south", 0);
    Kempston();
    Set("fake:2", "south", 1);
    EXPECT_EQ(Kempston(), kFire3) << "the device's own bindings";

    _router.ClearBindings("fake:2");
    EXPECT_EQ(Kempston(), kFire) << "the PlayStation pad falls back to the global bindings, still held";
}

TEST_F(InputRouter_Test, RemovingADeviceReleasesItsTargets)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "kempston:fire")});
    _router.SetRole("fake:1", DeviceRole::Player);
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire);
    _router.OnDeviceRemoved("fake:1");
    EXPECT_EQ(Kempston(), 0);
    _router.OnDeviceAdded(kPad);
    EXPECT_EQ(_router.Role("fake:1"), DeviceRole::Player) << "settings are kept by id across a replug";
    EXPECT_TRUE(Sample().empty()) << "a replugged pad starts released";
}

TEST_F(InputRouter_Test, InvalidBindingsAreRefusedWithTheReason)
{
    std::string error;
    EXPECT_FALSE(_router.SetBindings({}, {Bind({"southpaw"}, "kempston:fire")}, error));
    EXPECT_NE(error.find("unknown control 'southpaw'"), std::string::npos) << error;
    EXPECT_FALSE(_router.SetBindings({}, {Bind({"mouse.dx"}, "kempston:fire")}, error));
    EXPECT_NE(error.find("not a button"), std::string::npos) << error;
    BindingOptions turbo;
    turbo.turbo = Turbo::Classic;
    turbo.on = 0;
    EXPECT_FALSE(_router.SetBindings({}, {Bind({"south"}, "kempston:fire", turbo)}, error));
    EXPECT_NE(error.find("binding 0"), std::string::npos) << error;
}

/// Another client owns the controllers: what is held is let go, events are dropped; back, a control starts at rest
TEST_F(InputRouter_Test, Suspended_ReleasesHeldAndDropsEvents)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "kempston:fire"), To({"north"}, ActionTarget("debug.step_into"))});
    _router.SetRole("fake:1", DeviceRole::Player);
    Set("fake:1", "south", 1);
    Set("fake:1", "north", 1);
    EXPECT_EQ(Kempston(), kFire);
    _actions.clear();

    _router.SetSuspended(true);
    EXPECT_EQ(Kempston(), 0) << "the held fire is let go";
    ASSERT_EQ(_actions.size(), 1u);
    EXPECT_EQ(_actions[0].action, "debug.step_into");
    EXPECT_FALSE(_actions[0].pressed) << "the held action is released";
    _actions.clear();
    Set("fake:1", "south", 0);
    Set("fake:1", "south", 1);
    EXPECT_TRUE(Sample().empty()) << "events are dropped";
    EXPECT_TRUE(_actions.empty());

    _router.SetSuspended(false);
    EXPECT_TRUE(Sample().empty()) << "back: the controls start at rest";
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire);
}

TEST(ClientQueue_Test, TheLastActivatedLiveClientOwns)
{
    std::vector<int64_t> pids = ClientQueue::Parse("12\nbroken\n\n34\n12\n-5\n");
    EXPECT_EQ(pids, (std::vector<int64_t>{12, 34}));
    std::set<int64_t> alive{12, 34, 56};
    const ClientQueue::Alive lives = [&alive](int64_t pid) { return alive.count(pid) != 0; };
    EXPECT_EQ(ClientQueue::Owner(pids, lives), 12);

    ClientQueue::Claim(pids, 34, lives);
    EXPECT_EQ(pids, (std::vector<int64_t>{34, 12}));
    alive.erase(34);
    EXPECT_EQ(ClientQueue::Owner(pids, lives), 12) << "the owner died: the one active before it";
    ClientQueue::Claim(pids, 56, lives);
    EXPECT_EQ(pids, (std::vector<int64_t>{56, 12})) << "the dead ones are dropped";
    ClientQueue::Leave(pids, 56);
    EXPECT_EQ(ClientQueue::Format(pids), "12\n");
    alive.clear();
    EXPECT_EQ(ClientQueue::Owner(pids, lives), 0);
}

/// The service with the fake backend: devices and events reach the router, the source samples per instance
TEST(HostInputService_Test, FakeBackendThroughTheService)
{
    HostInputService service;
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* pads = fake.get();
    std::string reason;
    ASSERT_TRUE(service.AddBackend(std::move(fake), reason)) << reason;
    ASSERT_EQ(service.FindBackend("fake"), pads);

    ASSERT_TRUE(pads->Connect(kPad));
    EXPECT_FALSE(pads->Connect(kPad)) << "already connected";
    ASSERT_EQ(service.Router().Devices().size(), 1u);
    EXPECT_EQ(service.Router().Devices()[0].backend, "fake");
    const std::vector<BackendProbe> probe = service.Probe();
    ASSERT_EQ(probe.size(), 1u);
    EXPECT_TRUE(probe[0].running);
    EXPECT_EQ(probe[0].devices, 1u);

    Binding fire;
    fire.sources = {"south"};
    ASSERT_TRUE(ParseRetroTarget("kempston:fire", fire.target, reason)) << reason;
    ASSERT_TRUE(service.Router().SetBindings({}, {fire}, reason)) << reason;
    std::shared_ptr<IHostInputSource> source = service.SourceFor("emu-1");
    ASSERT_TRUE(pads->Press("fake:1", "south"));
    HostSample out;
    source->Sample(1, out);
    ASSERT_EQ(out.connectors.size(), 1u);
    EXPECT_EQ(out.connectors[0].connector, "kempston");
    EXPECT_EQ(out.connectors[0].mask, kFire);

    service.Stop();
    EXPECT_TRUE(service.Router().Devices().empty()) << "stopping the backends removes their devices";
    out.Clear();
    source->Sample(2, out);
    ASSERT_EQ(out.connectors.size(), 1u);
    EXPECT_EQ(out.connectors[0].mask, 0) << "and releases what they held";
}

/// region <C2b: layers, chords, targets>

/// testing.md Router_LayerReleasesHeld; DT-5 rules 2, 4, 5
TEST_F(InputRouter_Test, Router_LayerReleasesHeld)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "kempston:fire"), To({"paddle.p4"}, Layer(kDebugLayer)),
                 To({"south"}, ActionTarget("ttd.scrub_back"), kDebugLayer), Bind({"paddle.p4"}, "kempston:fire2")});
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire);

    Set("fake:1", "paddle.p4", 1);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer}));
    EXPECT_EQ(Kempston(), 0) << "the switch releases the held fire in the next sample";
    EXPECT_TRUE(_actions.empty()) << "south held across the switch is ignored until released";
    EXPECT_TRUE(_router.Consumes("fake:1", "paddle.p4")) << "the layer key is the layer's alone";

    Set("fake:1", "south", 0);
    Set("fake:1", "south", 1);
    ASSERT_EQ(_actions.size(), 1u);
    EXPECT_EQ(_actions[0].action, "ttd.scrub_back");
    EXPECT_TRUE(_actions[0].pressed);
    EXPECT_TRUE(Sample().empty()) << "debug is opaque: play's fire does nothing while it is up";

    Set("fake:1", "paddle.p4", 0);
    ASSERT_EQ(_actions.size(), 2u);
    EXPECT_FALSE(_actions[1].pressed) << "dropping the layer releases its held action";
    EXPECT_TRUE(Sample().empty()) << "south held across the drop: still ignored, fire2 never sent";
    Set("fake:1", "south", 0);
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire);
}

/// testing.md Router_OrListAndChord; DT-5 rule 4: the chord's members wait for the window
TEST_F(InputRouter_Test, Router_OrListAndChord)
{
    _router.OnDeviceAdded(kPad);
    Binding chord = To({"view", "menu"}, Layer(kDebugLayer, "toggle"));
    chord.chord = true;
    SetBindings({chord, Bind({"view"}, "kempston:fire2"), To({"menu"}, ActionTarget("osd.keyboard")),
                 To({"south"}, ActionTarget("ttd.pause"), kDebugLayer)});

    Set("fake:1", "view", 1);
    AdvanceMs(10);
    Set("fake:1", "menu", 1);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer})) << "the chord entered debug";
    AdvanceMs(100);
    EXPECT_TRUE(Sample().empty()) << "view's own binding never saw the press";
    Set("fake:1", "view", 0);
    Set("fake:1", "menu", 0);
    EXPECT_TRUE(_actions.empty()) << "nor menu's";

    Set("fake:1", "view", 1);
    Set("fake:1", "menu", 1);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer})) << "again: toggled off";
    Set("fake:1", "view", 0);
    Set("fake:1", "menu", 0);

    // A member alone: its binding acts once the window closes
    Set("fake:1", "view", 1);
    AdvanceMs(30);
    EXPECT_EQ(Kempston(), 0xFFFF) << "inside the window: held back";
    AdvanceMs(40);
    EXPECT_EQ(Kempston(), kFire2) << "the window closed at the sample";
    Set("fake:1", "view", 0);
    EXPECT_EQ(Kempston(), 0);

    // A tap inside the window: the press goes out at the release
    Set("fake:1", "menu", 1);
    AdvanceMs(20);
    Set("fake:1", "menu", 0);
    ASSERT_EQ(_actions.size(), 2u);
    EXPECT_EQ(_actions[0].action, "osd.keyboard");
    EXPECT_TRUE(_actions[0].pressed);
    EXPECT_FALSE(_actions[1].pressed);

    // A paused machine samples nothing: Poll closes the window
    Set("fake:1", "menu", 1);
    AdvanceMs(70);
    _router.Poll();
    ASSERT_EQ(_actions.size(), 3u);
    EXPECT_TRUE(_actions[2].pressed);
}

/// DT-5 rule 2: a shift layer overrides only what it names; layer modes
TEST_F(InputRouter_Test, Layers_ShiftOverridesWhatItNamesAndModes)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({Bind({"south"}, "kempston:fire"), Bind({"east"}, "kempston:fire2"), To({"lb"}, Layer("keys")),
                 To({"rb"}, Layer("keys", "toggle")), To({"view"}, Layer("keys", "oneshot")),
                 To({"south"}, Keys("SPACE"), "keys"), To({"west"}, Target{}, "keys"),
                 Bind({"west"}, "kempston:fire3")});
    std::vector<uint8_t> space;
    ASSERT_TRUE(ZxKeysFromName("space", space));

    Set("fake:1", "lb", 1);
    Set("fake:1", "south", 1);
    Set("fake:1", "east", 1);
    Set("fake:1", "west", 1);
    EXPECT_EQ(Kempston(), kFire2) << "east is not named by the layer: play's binding acts";
    EXPECT_EQ(_last.keys, space) << "south is the layer's";
    Set("fake:1", "lb", 0);
    EXPECT_EQ(Kempston(), 0) << "the drop releases everything held; west was unbound by the layer";
    EXPECT_TRUE(_last.keys.empty());
    for (const char* control : {"south", "east", "west"})
        Set("fake:1", control, 0);

    Set("fake:1", "rb", 1);
    Set("fake:1", "rb", 0);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer, "keys"})) << "toggle: up";
    Set("fake:1", "rb", 1);
    Set("fake:1", "rb", 0);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer})) << "and down";

    Set("fake:1", "view", 1);
    Set("fake:1", "view", 0);
    Set("fake:1", "east", 1);
    Set("fake:1", "east", 0);
    EXPECT_EQ(_router.Layers("fake:1").size(), 2u) << "oneshot: a control the layer does not bind keeps it up";
    Set("fake:1", "south", 1);
    Sample();
    EXPECT_EQ(_last.keys, space);
    Set("fake:1", "south", 0);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer})) << "dropped after the layer's press";
}

/// A layer key to a layer with no bindings is an ordinary button (DT-5 rule 6); a debugger remote has debug alone
TEST_F(InputRouter_Test, Layers_InertKeyAndTheDebuggerRemote)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({To({"paddle.p4"}, Layer(kDebugLayer)), Bind({"paddle.p4"}, "kempston:fire"),
                 Bind({"south"}, "kempston:fire2")});
    Set("fake:1", "paddle.p4", 1);
    EXPECT_EQ(Kempston(), kFire) << "no debug profile: the layer key is a button";
    Set("fake:1", "paddle.p4", 0);
    Sample();

    SetBindings({Bind({"south"}, "kempston:fire2"), To({"south"}, ActionTarget("ttd.step_back"), kDebugLayer)});
    _router.SetRole("fake:1", DeviceRole::DebuggerRemote);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer}));
    Set("fake:1", "south", 1);
    EXPECT_TRUE(Sample().empty()) << "a debugger remote drives no connector";
    ASSERT_EQ(_actions.size(), 1u);
    EXPECT_EQ(_actions[0].action, "ttd.step_back");
}

/// Which contexts take the player devices into the debugger: `debug` and `debug.*` always, `ttd` and `ttd.*` only
/// when somebody set them (a history alone keeps the pads in the game)
TEST_F(InputRouter_Test, Context_FollowsIntoDebug)
{
    EXPECT_TRUE(InputRouter::FollowsIntoDebug("debug", false));
    EXPECT_TRUE(InputRouter::FollowsIntoDebug("debug.memory", true));
    EXPECT_TRUE(InputRouter::FollowsIntoDebug("ttd", true));
    EXPECT_TRUE(InputRouter::FollowsIntoDebug("ttd.timecode", true));
    EXPECT_FALSE(InputRouter::FollowsIntoDebug("ttd", false)) << "the default with a history";
    EXPECT_FALSE(InputRouter::FollowsIntoDebug("play", true));
    EXPECT_FALSE(InputRouter::FollowsIntoDebug("debugger", true)) << "a name that only starts like one";
    EXPECT_FALSE(InputRouter::FollowsIntoDebug("", false));
}

/// A player pad follows its instance's context as the surfaces do (the debugger window, a Stream Deck page, a
/// ctx.set): in the debugger it is a debugger remote with no layer key, the context's layer above `debug`; a held
/// play target is released by the switch and the switch back; another instance's context leaves it alone
TEST_F(InputRouter_Test, Context_APlayerPadFollowsItsInstanceIntoTheDebugger)
{
    _router.OnDeviceAdded(kPad);
    _router.SetFocus("emu-1");
    SetBindings({Bind({"south"}, "kempston:fire"), To({"south"}, ActionTarget("run.step_in"), kDebugLayer),
                 To({"dpad.left"}, ActionTarget("ttd.step_back_frame"), "@ttd")});
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire);

    _router.SetContext("emu-1", "debug", true);
    EXPECT_TRUE(_router.PlayersFollow("emu-1"));
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer}));
    EXPECT_EQ(Kempston(), 0) << "the switch releases the fire";
    EXPECT_TRUE(_actions.empty()) << "south held across the switch waits for its release";
    Set("fake:1", "south", 0);
    Set("fake:1", "south", 1);
    ASSERT_EQ(_actions.size(), 1u);
    EXPECT_EQ(_actions[0].action, "run.step_in");
    EXPECT_TRUE(Sample().empty()) << "the debug layer drives no connector";
    Set("fake:1", "south", 0);

    _router.SetContext("emu-1", "ttd", false);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer})) << "a history alone: the game";
    _router.SetContext("emu-1", "ttd", true);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer, "@ttd"})) << "the deck's Time page";
    _actions.clear();
    Set("fake:1", "dpad.left", 1);
    ASSERT_EQ(_actions.size(), 1u);
    EXPECT_EQ(_actions[0].action, "ttd.step_back_frame");
    Set("fake:1", "dpad.left", 0);

    _router.SetContext("emu-2", "play", true);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer, "@ttd"})) << "another instance";
    _router.SetContext("emu-1", "play", true);
    EXPECT_FALSE(_router.PlayersFollow("emu-1"));
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer}));
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire) << "the game has the pad back";
}

/// A pad pinned to an instance follows that instance's context, not the focused one's
TEST_F(InputRouter_Test, Context_APinnedPadFollowsItsOwnInstance)
{
    _router.OnDeviceAdded(kPad);
    _router.OnDeviceAdded(kPad2);
    _router.SetFocus("emu-1");
    _router.SetInstanceMode("fake:2", InstanceMode::Pinned, "emu-2");
    SetBindings({Bind({"south"}, "kempston:fire"), To({"south"}, ActionTarget("run.step_in"), kDebugLayer)});

    _router.SetContext("emu-2", "debug.disasm", true);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kPlayLayer}));
    EXPECT_EQ(_router.Layers("fake:2"), (std::vector<std::string>{kDebugLayer}));
    _router.SetContext("emu-1", "debug", true);
    _router.SetContext("emu-2", "play", true);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer}));
    EXPECT_EQ(_router.Layers("fake:2"), (std::vector<std::string>{kPlayLayer}));
}

/// An action names the instance of the device that sent it: a pinned pad's runs on its own instance, a following
/// one's on the followed instance, none without a focus
TEST_F(InputRouter_Test, Actions_NameTheDevicesInstance)
{
    _router.OnDeviceAdded(kPad);
    _router.OnDeviceAdded(kPad2);
    _router.SetFocus("emu-1");
    _router.SetInstanceMode("fake:2", InstanceMode::Pinned, "emu-2");
    SetBindings({To({"north"}, ActionTarget("run.pause_toggle"))});

    Set("fake:1", "north", 1);
    Set("fake:2", "north", 1);
    ASSERT_EQ(_actions.size(), 2u);
    EXPECT_EQ(_actions[0].device, "fake:1");
    EXPECT_EQ(_actions[0].instance, "emu-1") << "the followed instance";
    EXPECT_EQ(_actions[1].device, "fake:2");
    EXPECT_EQ(_actions[1].instance, "emu-2") << "the pinned one, not the window's";
    _router.SetFocus({});
    Set("fake:1", "north", 0);
    ASSERT_EQ(_actions.size(), 3u);
    EXPECT_FALSE(_actions[2].pressed);
    EXPECT_TRUE(_actions[2].instance.empty()) << "no focus: no instance";
}

/// A pad's layer key tells the owner its `debug` layer went up and down (the owner sets the instance's context so
/// the other surfaces follow the pad); once each way, and down when the pad goes with the key held
TEST_F(InputRouter_Test, Context_TheLayerKeyReportsTheDebugLayer)
{
    std::vector<std::tuple<HostDeviceId, std::string, bool>> changes;
    _router.SetLayerSink([&changes](const HostDeviceId& device, const std::string& instance, bool up) {
        changes.emplace_back(device, instance, up);
    });
    _router.OnDeviceAdded(kPad);
    _router.SetFocus("emu-1");
    SetBindings({To({"paddle.p4"}, Layer(kDebugLayer)), To({"south"}, ActionTarget("run.step_in"), kDebugLayer),
                 Bind({"south"}, "kempston:fire")});

    Set("fake:1", "paddle.p4", 1);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0], std::make_tuple(HostDeviceId("fake:1"), std::string("emu-1"), true));
    // The owner's answer: the context follows the pad; the pad stays in its layer, nothing is reported again
    _router.SetContext("emu-1", "debug", true);
    Set("fake:1", "south", 1);
    Set("fake:1", "south", 0);
    EXPECT_EQ(changes.size(), 1u);
    EXPECT_EQ(_router.Layers("fake:1"), (std::vector<std::string>{kDebugLayer}));

    Set("fake:1", "paddle.p4", 0);
    ASSERT_EQ(changes.size(), 2u);
    EXPECT_EQ(changes[1], std::make_tuple(HostDeviceId("fake:1"), std::string("emu-1"), false));

    Set("fake:1", "paddle.p4", 1);
    ASSERT_EQ(changes.size(), 3u);
    _router.OnDeviceRemoved("fake:1");
    ASSERT_EQ(changes.size(), 4u);
    EXPECT_FALSE(std::get<2>(changes[3])) << "gone with the key held: down";
}

/// An encoder's steps run an action (debug-and-ttd.md §4.4): alone, or with buttons held while it turns; a button
/// held for a turn gives its own binding nothing, a press alone acts on its release
TEST_F(InputRouter_Test, Encoder_StepsAndButtonsHeldWhileItTurns)
{
    const HostDeviceInfo dial{"fake:9", "Dial", "surface-dial", {}, {}};
    _router.OnDeviceAdded(dial);
    _router.SetRole("fake:9", DeviceRole::DebuggerRemote);
    Binding held = To({"push", "knob"}, ActionTarget("ttd.jog_instructions"), kDebugLayer);
    held.chord = true;
    SetBindings({To({"knob"}, ActionTarget("ttd.jog_frames"), kDebugLayer), held,
                 To({"push"}, ActionTarget("run.pause_toggle"), kDebugLayer)});

    Set("fake:9", "knob", 3);
    ASSERT_EQ(_actions.size(), 1u);
    EXPECT_EQ(_actions[0].action, "ttd.jog_frames");
    EXPECT_EQ(_actions[0].value, 3.0f) << "the steps of the event";

    _actions.clear();
    Set("fake:9", "push", 1);
    EXPECT_TRUE(_actions.empty()) << "a press waits: a turn may follow";
    Set("fake:9", "knob", -2);
    Set("fake:9", "push", 0);
    ASSERT_EQ(_actions.size(), 1u) << "the turn took the press";
    EXPECT_EQ(_actions[0].action, "ttd.jog_instructions");
    EXPECT_EQ(_actions[0].value, -2.0f);

    _actions.clear();
    Set("fake:9", "push", 1);
    Set("fake:9", "push", 0);
    ASSERT_EQ(_actions.size(), 2u) << "a press alone acts on its release";
    EXPECT_EQ(_actions[0].action, "run.pause_toggle");
    EXPECT_TRUE(_actions[0].pressed);
    EXPECT_FALSE(_actions[1].pressed);

    std::string error;
    EXPECT_FALSE(_router.SetBindings({}, {To({"knob"}, Retro("kempston:fire"))}, error));
    EXPECT_NE(error.find("drive an action only"), std::string::npos) << error;
}

/// `curve: scrub`: the action gets the trigger's level each time it changes, 0 on release
TEST_F(InputRouter_Test, Level_TheScrubActionGetsTheTriggerLevel)
{
    _router.OnDeviceAdded(kPad);
    _router.SetRole("fake:1", DeviceRole::DebuggerRemote);
    Binding scrub = To({"lt"}, ActionTarget("ttd.scrub_back"), kDebugLayer);
    scrub.options.level = true;
    SetBindings({scrub});

    Set("fake:1", "lt", 0.25f);
    Set("fake:1", "lt", 0.75f);
    Set("fake:1", "lt", 0);
    ASSERT_EQ(_actions.size(), 3u);
    EXPECT_TRUE(_actions[0].pressed);
    EXPECT_EQ(_actions[0].value, 0.25f) << "below the click too";
    EXPECT_EQ(_actions[1].value, 0.75f);
    EXPECT_FALSE(_actions[2].pressed);
    EXPECT_EQ(_actions[2].value, 0.0f);
}

TEST_F(InputRouter_Test, Targets_KeysMacroAndMouse)
{
    _router.OnDeviceAdded(kPad);
    Target macro;
    std::string error;
    ASSERT_TRUE(ParseMacroTarget({"J", "SYM+P"}, macro, error)) << error;
    SetBindings({To({"north"}, Keys("EDIT")), To({"west"}, macro), To({"rstick.x"}, Mouse("dx", 4)),
                 To({"dpad.up"}, Mouse("dy", -3)), To({"south"}, Mouse("left")), To({"rb"}, Mouse("wheel", 1))});

    std::vector<uint8_t> edit;
    ASSERT_TRUE(ZxKeysFromName("caps+1", edit));
    Set("fake:1", "north", 1);
    Sample();
    EXPECT_EQ(_last.keys.size(), 2u);
    EXPECT_TRUE(std::is_permutation(_last.keys.begin(), _last.keys.end(), edit.begin())) << "EDIT is CAPS and 1";
    Set("fake:1", "north", 0);

    // Each step one frame held, one released
    std::vector<uint8_t> j;
    std::vector<uint8_t> quote;
    ASSERT_TRUE(ZxKeysFromName("j", j));
    ASSERT_TRUE(ZxKeysFromName("\"", quote));
    Set("fake:1", "west", 1);
    Set("fake:1", "west", 0);
    std::vector<size_t> sizes;
    for (int f = 0; f < 5; f++)
    {
        Sample();
        sizes.push_back(_last.keys.size());
        if (f == 0)
        {
            EXPECT_EQ(_last.keys, j);
        }
        if (f == 2)
        {
            EXPECT_TRUE(std::is_permutation(_last.keys.begin(), _last.keys.end(), quote.begin()));
        }
    }
    EXPECT_EQ(sizes, (std::vector<size_t>{1, 0, 2, 0, 0}));

    // Full deflection: 4 counts a frame; the D-pad up at -3 (+ down in the profile) is 3 up for the machine
    Set("fake:1", "rstick.x", 1.0f);
    Set("fake:1", "dpad.up", 1);
    Set("fake:1", "south", 1);
    Set("fake:1", "rb", 1);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 4);
    EXPECT_EQ(_last.mouse.dy, 3);
    EXPECT_EQ(_last.mouse.buttons, 0x01);
    EXPECT_EQ(_last.mouse.wheel, 1);
    Sample();
    EXPECT_EQ(_last.mouse.wheel, 0) << "one notch per press";
    Set("fake:1", "rstick.x", 0.1f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0) << "inside the dead zone";
}

/// A touchpad drives the pointer like a laptop's pad: its finger's travel, not where it rests (mapping-and-profiles.md §3)
TEST_F(InputRouter_Test, TouchpadMouse_TheFingersTravelMovesThePointer)
{
    _router.OnDeviceAdded(kPad);
    Binding x = To({"rtouchpad.x"}, Mouse("dx", 100));
    Binding y = To({"rtouchpad.y"}, Mouse("dy", 100));
    x.options.analog.padAccel = 0.0f;  // linear: the counts are exact
    y.options.analog.padAccel = 0.0f;
    SetBindings({x, y});

    // The finger lands at the right edge: no jump, nothing moves, however far from the centre it rests
    Set("fake:1", "rtouchpad.touch", 1);
    Set("fake:1", "rtouchpad.x", 0.75f);
    Set("fake:1", "rtouchpad.y", -0.5f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0) << "the first sample of a touch only anchors";
    EXPECT_EQ(_last.mouse.dy, 0);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0) << "a finger resting off the centre is not a stick held over";

    // A quarter of the pad to the right and down: 25 counts (scale 100), the machine's y is up
    Set("fake:1", "rtouchpad.x", 1.0f);
    Set("fake:1", "rtouchpad.y", -0.25f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 25);
    EXPECT_EQ(_last.mouse.dy, -25);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0) << "the finger stopped";

    // Lifted: the pad reads the centre, which is not a swipe
    Set("fake:1", "rtouchpad.touch", 0);
    Set("fake:1", "rtouchpad.x", 0.0f);
    Set("fake:1", "rtouchpad.y", 0.0f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0);
    EXPECT_EQ(_last.mouse.dy, 0);

    // The next touch anchors afresh, then moves left
    Set("fake:1", "rtouchpad.touch", 1);
    Set("fake:1", "rtouchpad.x", 0.5f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0) << "no jump from the centre to where the finger landed";
    Set("fake:1", "rtouchpad.x", 0.25f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, -25);
}

TEST_F(InputRouter_Test, TouchpadMouse_AFasterSwipeGoesFartherWithAcceleration)
{
    _router.OnDeviceAdded(kPad);
    SetBindings({To({"rtouchpad.x"}, Mouse("dx", 100))});  // the default accel
    Set("fake:1", "rtouchpad.touch", 1);
    Set("fake:1", "rtouchpad.x", 0.0f);
    Sample();

    // Slow: a small travel is nearly linear
    Set("fake:1", "rtouchpad.x", 0.01f);
    Sample();
    const int slow = _last.mouse.dx;
    Set("fake:1", "rtouchpad.x", 0.01f);
    Sample();
    EXPECT_LE(slow, 1) << "0.01 of the pad, a hundred counts per unit: one count at most";

    // Fast: the same travel ten times over goes more than ten times as far
    Set("fake:1", "rtouchpad.x", 0.11f);
    Sample();
    EXPECT_GT(_last.mouse.dx, 10) << "accelerated: the gain grows with the speed";
    EXPECT_LE(_last.mouse.dx, 100 * 5 / 10) << "the gain is capped";
}

// A touch whose position report arrives late (the contact flag first, the centre a pad reads untouched) must not leap
TEST_F(InputRouter_Test, TouchpadMouse_ALateReportReAnchorsInsteadOfLeaping)
{
    _router.OnDeviceAdded(kPad);
    Binding x = To({"rtouchpad.x"}, Mouse("dx", 100));
    x.options.analog.padAccel = 0.0f;
    SetBindings({x});

    Set("fake:1", "rtouchpad.touch", 1);  // the contact first, the pad still reads the centre
    Set("fake:1", "rtouchpad.x", 0.0f);
    Sample();
    Set("fake:1", "rtouchpad.x", 0.875f);  // the real position arrives: not 87 counts of travel
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0) << "a jump no finger makes only moves the anchor";
    Set("fake:1", "rtouchpad.x", 0.9375f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 6) << "then the travel counts from there (0.0625 * 100)";
}

TEST_F(InputRouter_Test, TouchpadMouse_InertiaCoastsAfterTheLiftAndStops)
{
    _router.OnDeviceAdded(kPad);
    Binding x = To({"rtouchpad.x"}, Mouse("dx", 100));
    x.options.analog.padAccel = 0.0f;
    x.options.analog.padInertia = true;
    SetBindings({x});

    Set("fake:1", "rtouchpad.touch", 1);
    Set("fake:1", "rtouchpad.x", 0.0f);
    Sample();
    Set("fake:1", "rtouchpad.x", 0.25f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 25);

    Set("fake:1", "rtouchpad.touch", 0);
    Set("fake:1", "rtouchpad.x", 0.0f);
    Sample();
    const int first = _last.mouse.dx;
    EXPECT_EQ(first, 25) << "the pointer carries on at the speed of the lift";
    std::vector<int> counts{first};
    int zeros = 0;
    for (int f = 0; f < 300 && zeros < 3; f++)
    {
        Sample();
        zeros = _last.mouse.dx == 0 ? zeros + 1 : 0;
        counts.push_back(_last.mouse.dx);
    }
    EXPECT_EQ(zeros, 3) << "it stops";
    int total = 0;
    for (size_t i = 0; i < counts.size(); i++)
    {
        total += counts[i];
        // Whole counts carry a fraction from frame to frame (+-1): the trend is checked four frames apart
        if (counts[i] > 8 && i + 4 < counts.size())
        {
            EXPECT_LT(counts[i + 4], counts[i]) << "slowing at " << i;
        }
    }
    EXPECT_GT(total, 150) << "after travelling on a while (the geometric tail of 25 at 0.9 is about 250)";
    EXPECT_LT(total, 300) << "and no farther";

    // A new touch stops it at once
    Set("fake:1", "rtouchpad.touch", 1);
    Set("fake:1", "rtouchpad.x", 0.5f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 0);
}

TEST_F(InputRouter_Test, TouchpadMouse_AStickStillSetsASpeed)
{
    // The same target from a stick keeps the joystick-mouse meaning: the deflection is the speed
    _router.OnDeviceAdded(kPad);
    SetBindings({To({"rstick.x"}, Mouse("dx", 4))});
    Set("fake:1", "rstick.x", 1.0f);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 4);
    Sample();
    EXPECT_EQ(_last.mouse.dx, 4) << "held over: still moving";
}

/// mapping-and-profiles.md §4.2
TEST_F(InputRouter_Test, Consume_KeyboardBindings)
{
    const HostDeviceInfo keyboard{"kbd:system", "Keyboard", "keyboard", {}, {}};
    _router.OnDeviceAdded(keyboard);
    Binding pass = Bind({"key.kp5"}, "kempston:fire2");
    pass.options.consume = false;
    SetBindings({Bind({"key.kp8"}, "kempston:up"), pass}, "kbd:system");
    EXPECT_TRUE(_router.Consumes("kbd:system", "key.kp8"));
    EXPECT_FALSE(_router.Consumes("kbd:system", "key.kp5")) << "pass: the ZX keyboard sees it too";
    EXPECT_FALSE(_router.Consumes("kbd:system", "key.a"));
    _router.SetRole("kbd:system", DeviceRole::Disabled);
    EXPECT_FALSE(_router.Consumes("kbd:system", "key.kp8")) << "a disabled device takes nothing";
}

TEST_F(InputRouter_Test, InvalidTargetsAreRefusedWithTheReason)
{
    std::string error;
    Target target;
    EXPECT_FALSE(ParseKeysTarget("CAPS+HYPER", target, error));
    EXPECT_NE(error.find("edit"), std::string::npos) << error;
    EXPECT_FALSE(ParseMouseTarget("dz", 1, target, error));
    EXPECT_FALSE(ParseLayerTarget("keys", "sticky", target, error));
    EXPECT_FALSE(ParseMacroTarget({}, target, error));

    Binding chord = To({"south", "lstick"}, Retro("kempston:fire"));
    chord.chord = true;
    EXPECT_FALSE(_router.SetBindings({}, {chord}, error));
    EXPECT_NE(error.find("not a button"), std::string::npos) << error;
    EXPECT_FALSE(_router.SetBindings({}, {To({"lstick"}, Mouse("dx"))}, error));
    EXPECT_FALSE(_router.SetBindings({}, {To({"lb"}, Layer("keys"), "keys")}, error)) << "a layer cannot switch itself";
}

/// endregion </C2b>

/// region <C7: repeat>

/// mapping-and-profiles.md §1.3 `repeat: {delay, rate}`: a held action runs again on the host clock, after the delay
/// and then every `rate` frames of 20 ms; a late poll runs it once, the release stops it
TEST_F(InputRouter_Test, Repeat_AHeldActionRunsAgainOnTheHostClock)
{
    _router.OnDeviceAdded(kPad);
    Binding step = To({"dpad.right"}, ActionTarget("run.step_over"));
    step.options.repeatDelay = 15;  // 300 ms
    step.options.repeatRate = 4;    // 80 ms
    SetBindings({step});
    auto presses = [this] {
        return std::count_if(_actions.begin(), _actions.end(), [](const ActionEvent& a) { return a.pressed; });
    };

    Set("fake:1", "dpad.right", 1);
    EXPECT_EQ(presses(), 1);
    EXPECT_EQ(_router.NextDeadline(), _now + 300'000'000) << "the timer's deadline: the first repeat";
    AdvanceMs(299);
    _router.Poll();
    EXPECT_EQ(presses(), 1) << "not before the delay";
    AdvanceMs(1);
    _router.Poll();
    EXPECT_EQ(presses(), 2) << "at the delay";
    AdvanceMs(80);
    _router.Poll();
    EXPECT_EQ(presses(), 3) << "then every rate";
    AdvanceMs(400);
    _router.Poll();
    EXPECT_EQ(presses(), 4) << "a late poll runs it once, no burst";
    Sample();  // a running machine's frame boundary runs the repeats too
    AdvanceMs(80);
    Sample();
    EXPECT_EQ(presses(), 5);

    Set("fake:1", "dpad.right", 0);
    EXPECT_FALSE(_actions.back().pressed) << "the release";
    EXPECT_EQ(_router.NextDeadline(), UINT64_MAX) << "nothing waits";
    AdvanceMs(1000);
    _router.Poll();
    EXPECT_EQ(presses(), 5) << "released: no more repeats";
}

/// A held retro control is released for one emulated frame after the delay and then every `rate` frames
TEST_F(InputRouter_Test, Repeat_AHeldRetroControlReleasesAFrame)
{
    _router.OnDeviceAdded(kPad);
    BindingOptions options;
    options.repeatDelay = 3;
    options.repeatRate = 4;
    SetBindings({Bind({"south"}, "kempston:fire", options)});

    Set("fake:1", "south", 1);
    std::string seen;
    for (int i = 0; i < 12; i++)
        seen += Kempston() == kFire ? '1' : '0';
    EXPECT_EQ(seen, "111011101110");
    EXPECT_EQ(Kempston(), kFire) << "held again after the released frame";
    Set("fake:1", "south", 0);
    EXPECT_EQ(Kempston(), 0);
    Set("fake:1", "south", 1);
    EXPECT_EQ(Kempston(), kFire) << "a new press counts from its own frame";
    EXPECT_EQ(Kempston(), kFire);
}

TEST_F(InputRouter_Test, Repeat_RefusedWhereItMeansNothing)
{
    std::string error;
    BindingOptions options;
    options.repeatDelay = 10;
    options.repeatRate = 1;
    EXPECT_FALSE(_router.SetBindings({}, {Bind({"south"}, "kempston:fire", options)}, error));
    EXPECT_NE(error.find("rate of 2 or more"), std::string::npos) << error;
    options.repeatRate = 4;
    options.turbo = Turbo::Classic;
    options.on = options.off = 2;
    EXPECT_FALSE(_router.SetBindings({}, {Bind({"south"}, "kempston:fire", options)}, error));
    EXPECT_NE(error.find("not with turbo"), std::string::npos) << error;
    Binding mouse = To({"lstick.x"}, Mouse("dx"));
    mouse.options.repeatDelay = 10;
    mouse.options.repeatRate = 4;
    EXPECT_FALSE(_router.SetBindings({}, {mouse}, error));
    EXPECT_NE(error.find("key, retro or action"), std::string::npos) << error;
    Binding scrub = To({"lt"}, ActionTarget("ttd.scrub_back"));
    scrub.options.level = true;
    scrub.options.repeatDelay = 10;
    scrub.options.repeatRate = 4;
    EXPECT_FALSE(_router.SetBindings({}, {scrub}, error)) << "a level action is not pressed again";
}

/// A paused machine samples nothing: the service's timer runs the repeat (and closes chord windows) by itself
TEST(HostInputService_Test, Repeat_TheTimerRunsItWhilePaused)
{
    HostInputService service;
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* pads = fake.get();
    std::string reason;
    ASSERT_TRUE(service.AddBackend(std::move(fake), reason)) << reason;
    ASSERT_TRUE(pads->Connect(kPad));
    std::atomic<int> presses{0};
    service.Router().SetActionSink([&](const ActionEvent& action) {
        if (action.pressed)
            presses++;
    });
    Binding step = To({"dpad.right"}, ActionTarget("run.step_over"));
    step.options.repeatDelay = 1;  // 20 ms
    step.options.repeatRate = 1;
    ASSERT_TRUE(service.Router().SetBindings({}, {step}, reason)) << reason;

    ASSERT_TRUE(pads->Press("fake:1", "dpad.right"));
    // Two repeats: 40 ms of host time, the timer's own (no frame samples the router here)
    ASSERT_TRUE(TestWait::For([&] { return presses.load() >= 3; })) << presses.load();
    ASSERT_TRUE(pads->Release("fake:1", "dpad.right"));
    const int after = presses.load();
    EXPECT_EQ(service.Router().NextDeadline(), UINT64_MAX);
    EXPECT_EQ(presses.load(), after);
    service.Stop();
}

/// endregion </C7: repeat>

TEST_F(InputRouter_Test, PromoteMovesTheChosenSettings)
{
    // A gc: device had a role and a pin; its IOHID id takes over (architecture.md §5)
    _router.SetRole("gc:pro-controller#1", DeviceRole::DebuggerRemote);
    _router.SetInstanceMode("gc:pro-controller#1", InstanceMode::Pinned, "emu-2");
    _router.Promote("gc:pro-controller#1", "fake:1");
    EXPECT_EQ(_router.Role("fake:1"), DeviceRole::DebuggerRemote);
    EXPECT_TRUE(_router.RoleSet("fake:1"));

    // A device with settings of its own keeps them
    _router.SetRole("fake:2", DeviceRole::Disabled);
    _router.Promote("gc:pro-controller#1", "fake:2");
    EXPECT_EQ(_router.Role("fake:2"), DeviceRole::Disabled);
    // Nothing chosen for the old id: nothing moves
    _router.Promote("gc:unknown#1", "fake:3");
    EXPECT_FALSE(_router.RoleSet("fake:3"));
}

TEST(HostInputService_Test, PromotionsAreKeptForTheProfileStore)
{
    // The service moves the router settings and keeps the promotion for the store's alias (architecture.md §5)
    HostInputService service;
    service.Router().SetRole("gc:pro-controller#1", DeviceRole::DebuggerRemote);
    const uint64_t revision = service.Revision();
    service.OnDevicePromoted("gc:pro-controller#1", "bt:057e:2009:1");
    EXPECT_GT(service.Revision(), revision);
    EXPECT_EQ(service.Router().Role("bt:057e:2009:1"), DeviceRole::DebuggerRemote);
    const auto promotions = service.TakePromotions();
    ASSERT_EQ(promotions.size(), 1u);
    EXPECT_EQ(promotions[0].first, "gc:pro-controller#1");
    EXPECT_EQ(promotions[0].second, "bt:057e:2009:1");
    EXPECT_TRUE(service.TakePromotions().empty()) << "each once";
}

/// A switch trigger (ZL / ZR): a pad sends `lt` at full travel, an older layout or a driver `lt.click` alone; a
/// binding to either name fires for both
TEST_F(InputRouter_Test, Trigger_SwitchTriggersDriveLtAndLtClick)
{
    _router.OnDeviceAdded(kPad);
    _router.OnDeviceAdded(kPad2);
    SetBindings({Bind({"lt.click"}, "kempston:fire"), Bind({"rt"}, "kempston:fire2")});

    Set("fake:1", "lt", 1);
    EXPECT_EQ(Kempston(), kFire) << "a digital ZL as `lt` at full travel clicks `lt.click`";
    Set("fake:1", "lt", 0);
    EXPECT_EQ(Kempston(), 0);

    Set("fake:2", "lt.click", 1);
    Set("fake:2", "rt.click", 1);
    EXPECT_EQ(Kempston(), kFire | kFire2) << "a device sending only `lt.click` / `rt.click` drives both names";
    Set("fake:2", "lt.click", 0);
    Set("fake:2", "rt.click", 0);
    EXPECT_EQ(Kempston(), 0);
}
