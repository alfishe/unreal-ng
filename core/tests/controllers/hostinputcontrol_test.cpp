/// @file hostinputcontrol_test.cpp
/// @brief The host verbs every surface calls (surfaces.md §2): profiles listed with the shipped games of the index,
/// one profile as YAML, save / delete in the user directory, the manual game profile, the effective bindings with
/// their source, bind / unbind in a user profile, the haptics of the devices and their test effects, the errors, and
/// Process without an owner.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#include "_helpers/testpathhelper.h"
#include "_helpers/testwaithelper.h"
#include "devicedatabase.h"
#include "fake/fakebackend.h"
#include "hostinputcontrol.h"
#include "haptics/hapticprofile.h"
#include "hostinputservice.h"

using namespace controllers;

namespace
{
/// The Qt client's HostControllers, without Qt: a store, the last context, a user directory
class FakeOwner : public IHostInputOwner
{
public:
    explicit FakeOwner(const std::string& userDir) : _userDir(userDir)
    {
        std::vector<std::string> errors;
        _store.OpenGames((TestPathHelper::FindProjectRoot() / "data" / "software").string(),
                         errors);
        _context.machine = "next";
        _context.devices = {{"bt:054c:0ce6:1", "DualSense", "dualsense", "playstation", "fake"}};
        Reapply();
    }
    ProfileStore& Profiles() override
    {
        return _store;
    }
    ProfileContext Context() const override
    {
        return _context;
    }
    const ResolvedProfiles& Resolved() const override
    {
        return _resolved;
    }
    std::string UserProfileDir() const override
    {
        return _userDir;
    }
    std::string ManualProfile() const override
    {
        return _manual;
    }
    void SetManualProfile(const std::string& id) override
    {
        _manual = id;
        Reapply();
    }
    void Reapply() override
    {
        _context.manual = _manual.empty() ? std::vector<std::string>{} : std::vector<std::string>{_manual};
        std::vector<std::string> errors;
        _store.LoadGamesFor(_context, errors);
        _resolved = _store.Resolve(_context);
        _underTrial = _resolved.haptics;
        if (!_trial.IsNull())
            _resolved.haptics = OverlayHaptics(_resolved.haptics, _trial);
        reapplied++;
    }
    std::string SetHapticsTrial(const JsonValue& overlay, std::string& message) override
    {
        (void)message;
        _trial = overlay;
        Reapply();
        return {};
    }
    JsonValue HapticsTrial() const override
    {
        return _trial;
    }
    JsonValue HapticsUnderTrial() const override
    {
        return _underTrial;
    }
    HostInputService* Input() override
    {
        return input;
    }
    JsonValue MachineInputs() const override
    {
        return machineInputs;
    }
    void SetDevices(std::vector<HostDeviceInfo> devices)
    {
        _context.devices = std::move(devices);
    }
    /// The Qt client's computes them with core/swsignature; here a table of path -> signatures
    bool SignaturesOf(const std::string& path, ProfileContext& context, std::string& error) override
    {
        const auto it = signaturesOf.find(path);
        if (it == signaturesOf.end())
        {
            error = "cannot read '" + path + "'";
            return false;
        }
        context.signatures = it->second;
        return true;
    }
    void SetProgram(std::vector<std::string> signatures)
    {
        _context.signatures = std::move(signatures);
        Reapply();
    }
    std::map<std::string, std::vector<std::string>> signaturesOf;
    int reapplied = 0;
    HostInputService* input = nullptr;
    JsonValue machineInputs;

private:
    ProfileStore _store;
    ProfileContext _context;
    ResolvedProfiles _resolved;
    JsonValue _trial;
    JsonValue _underTrial;
    std::string _userDir;
    std::string _manual;
};

const JsonValue* FindItem(const JsonValue& list, const std::string& field, const std::string& value)
{
    for (const JsonValue& item : list.Items())
        if (const JsonValue* member = item.Find(field); member != nullptr && member->AsString() == value)
            return &item;
    return nullptr;
}
}  // namespace

TEST(HostInputControl_Test, ProfilesApplyAndBindings)
{
    namespace fs = std::filesystem;
    const fs::path root = TestPathHelper::GetUniqueTestScratchPath("host-profiles");
    FakeOwner owner(root.string());
    HostInputControl control(owner);

    HostReply reply = control.Execute({"profiles", {{"set", "game"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const JsonValue* vradark = FindItem(*reply.body.Find("profiles"), "id", "builtin/game/vradarks-revenge");
    ASSERT_NE(vradark, nullptr) << "the index lists the shipped games";
    EXPECT_FALSE(vradark->Find("loaded")->AsBool()) << "not parsed before a match";

    reply = control.Execute({"profile", {{"id", "builtin/game/vradarks-revenge"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_NE(reply.body.Find("yaml")->AsString().find("extends: [scheme/wasd, scheme/kempston-mouse]"),
              std::string::npos)
        << reply.body.Find("yaml")->AsString();

    reply = control.Execute({"apply", {{"id", "builtin/game/vradarks-revenge"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(owner.ManualProfile(), "builtin/game/vradarks-revenge");
    reply = control.Execute({"bindings", {{"layer", "play"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const JsonValue* south = FindItem(*reply.body.Find("bindings"), "control", "south");
    ASSERT_NE(south, nullptr);
    EXPECT_EQ(south->Find("profile")->AsString(), "builtin/game/vradarks-revenge");
    EXPECT_EQ(south->Find("spec")->Find("key")->AsString(), "ENTER");
    const JsonValue* aim = FindItem(*reply.body.Find("bindings"), "control", "lt.click");
    ASSERT_NE(aim, nullptr);
    EXPECT_EQ(aim->Find("profile")->AsString(), "scheme/kempston-mouse") << "a scheme's binding names the scheme";

    // bind copies the shipped game into a user profile of the same id, which overrides it; delete brings it back
    reply = control.Execute(
        {"bind", {{"control", "south"}, {"spec", "{ key: SPACE }"}, {"profile", "builtin/game/vradarks-revenge"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(fs::is_regular_file(root / "games" / "vradarks-revenge.yaml"));
    reply = control.Execute({"bindings", {}});
    EXPECT_EQ(FindItem(*reply.body.Find("bindings"), "control", "south")->Find("spec")->Find("key")->AsString(),
              "SPACE");
    reply = control.Execute({"delete", {{"id", "builtin/game/vradarks-revenge"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_FALSE(fs::exists(root / "games" / "vradarks-revenge.yaml"));
    reply = control.Execute({"bindings", {}});
    EXPECT_EQ(FindItem(*reply.body.Find("bindings"), "control", "south")->Find("spec")->Find("key")->AsString(),
              "ENTER")
        << "the shipped game came back from the index";

    reply = control.Execute({"apply", {{"id", "none"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(owner.ManualProfile().empty());

    // A family's user profile (below a game, so with none applied); the device's bindings follow it
    reply = control.Execute({"bind", {{"control", "north"}, {"spec", R"({"key": "Q"})"}, {"family", "dualsense"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("profile")->AsString(), "user/dualsense");
    reply = control.Execute({"bindings", {{"device", "bt:054c:0ce6:1"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("scope")->AsString(), "family:dualsense");
    EXPECT_EQ(FindItem(*reply.body.Find("bindings"), "control", "north")->Find("profile")->AsString(),
              "user/dualsense");
    reply = control.Execute({"unbind", {{"control", "north"}, {"family", "dualsense"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;

    // The pad works as Sinclair 1: the family's profile extends the scheme, its keys come from it; none undoes it
    reply = control.Execute({"scheme", {{"id", "scheme/sinclair-1"}, {"family", "dualsense"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(owner.Profiles().Find("user/dualsense")->extends, std::vector<std::string>{"scheme/sinclair-1"});
    reply = control.Execute({"bindings", {{"device", "bt:054c:0ce6:1"}}});
    const JsonValue* left = FindItem(*reply.body.Find("bindings"), "control", "dpad.left");
    ASSERT_NE(left, nullptr);
    EXPECT_EQ(left->Find("profile")->AsString(), "scheme/sinclair-1");
    EXPECT_EQ(control.Execute({"scheme", {{"id", "builtin/play/pad-default"}, {"family", "dualsense"}}}).error,
              "bad-request")
        << "only a scheme";
    reply = control.Execute({"scheme", {{"id", "none"}, {"family", "dualsense"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(owner.Profiles().Find("user/dualsense")->extends.empty());
    EXPECT_EQ(HostInputControl::UserProfileFor("bt:054c:0ce6:1", "dualsense"), "user/device-bt_054c_0ce6_1");

    fs::remove_all(root);
}

TEST(HostInputControl_Test, ErrorsSayWhy)
{
    namespace fs = std::filesystem;
    const fs::path root = TestPathHelper::GetUniqueTestScratchPath("host-errors");
    FakeOwner owner(root.string());
    HostInputControl control(owner);

    HostReply reply = control.Execute({"profile", {{"id", "nope"}}});
    EXPECT_EQ(reply.error, "unknown-profile");
    EXPECT_EQ(reply.HttpStatus(), 404);
    reply = control.Execute({"delete", {{"id", "builtin/play/pad-default"}}});
    EXPECT_EQ(reply.error, "read-only");
    reply = control.Execute({"bind", {{"control", "southh"}, {"spec", "{ key: ENTER }"}}});
    EXPECT_EQ(reply.error, "invalid-binding");
    EXPECT_NE(reply.message.find("southh"), std::string::npos) << reply.message;
    reply = control.Execute({"profiles", {{"sett", "game"}}});
    EXPECT_EQ(reply.error, "bad-request");
    EXPECT_NE(reply.message.find("set, machine"), std::string::npos) << "lists the options: " << reply.message;
    reply = control.Execute({"apply", {{"id", "scheme/wasd"}}});
    EXPECT_EQ(reply.error, "bad-request") << "a scheme is not a game profile";
    reply = control.Execute({"frob", {}});
    EXPECT_EQ(reply.error, "bad-request");
    reply = control.Execute({"save", {{"text", "schema: 1\nkind: play\nid: user/mine\nlayers:\n  play:\n"
                                                "    west: { key: \"5\" }\n"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(fs::is_regular_file(root / "play" / "mine.yaml"));

    HostInputControl::SetOwner(nullptr);
    EXPECT_EQ(HostInputControl::Process({"context", {}}).error, "unavailable");
    HostInputControl::SetOwner(&owner);
    EXPECT_TRUE(HostInputControl::Process({"context", {}}).Ok());
    HostInputControl::SetOwner(nullptr);
    fs::remove_all(root);
}

TEST(HostInputControl_Test, HapticsListsTheEffectsAndRumblePlaysThem)
{
    FakeOwner owner(TestPathHelper::GetUniqueTestScratchPath("host-haptics"));
    HostInputControl control(owner);
    const HostDeviceInfo pad{"fake:1", "Pad", "xbox", "xbox", "fake"};
    const HostDeviceInfo keyboard{"fake:kbd", "Keyboard", "keyboard", "keyboard", "fake"};
    owner.SetDevices({pad, keyboard});

    HostReply reply = control.Execute({"haptics", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const JsonValue* none = FindItem(*reply.body.Find("devices"), "id", "fake:1");
    ASSERT_NE(none, nullptr);
    EXPECT_FALSE(none->Find("available")->AsBool()) << "no host output without a service";
    EXPECT_EQ(control.Execute({"rumble", {{"device", "fake:1"}}}).error, "unavailable");

    HostInputService service;
    auto owned = std::make_unique<FakeBackend>();
    FakeBackend* fake = owned.get();
    std::string reason;
    ASSERT_TRUE(service.AddBackend(std::move(owned), reason)) << reason;
    ASSERT_TRUE(fake->Connect(pad));
    ASSERT_TRUE(fake->Connect(keyboard));
    owner.input = &service;

    reply = control.Execute({"haptics", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const JsonValue* motors = FindItem(*reply.body.Find("devices"), "id", "fake:1");
    ASSERT_NE(motors, nullptr);
    EXPECT_TRUE(motors->Find("available")->AsBool()) << motors->Find("reason")->AsString();
    EXPECT_EQ(motors->Find("actuators")->Dump(), R"(["low","high"])") << "a backend's default: the two motors";
    ASSERT_NE(FindItem(*motors->Find("effects"), "id", "clicks"), nullptr);
    EXPECT_EQ(FindItem(*motors->Find("effects"), "id", "left-trigger"), nullptr) << "no trigger motors";
    const JsonValue* keys = FindItem(*reply.body.Find("devices"), "id", "fake:kbd");
    ASSERT_NE(keys, nullptr);
    EXPECT_FALSE(keys->Find("available")->AsBool());
    EXPECT_EQ(keys->Find("reason")->AsString(), "Keyboards and mice have no motors");
    EXPECT_EQ(keys->Find("effects")->Items().size(), 0u);

    reply = control.Execute({"haptics", {{"device", "fake:1"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("devices")->Items().size(), 1u) << "device= keeps only that one";

    reply = control.Execute({"rumble", {{"device", "fake:1"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("effect")->AsString(), "identify") << "identify by default";
    EXPECT_GT(fake->Rumble("fake:1").low, 0.0f) << "identify pulses both motors";
    EXPECT_GT(fake->Rumble("fake:1").high, 0.0f);
    service.Haptics().StopAll();

    reply = control.Execute({"rumble", {{"device", "fake:1"}, {"effect", "high"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(fake->Rumble("fake:1").low, 0.0f);
    EXPECT_GT(fake->Rumble("fake:1").high, 0.0f) << "the high-frequency motor alone";

    reply = control.Execute({"rumble", {{"device", "fake:1"}, {"effect", "left-trigger"}}});
    EXPECT_EQ(reply.error, "bad-request");
    EXPECT_NE(reply.message.find("it has: identify, low, high, clicks, swell"), std::string::npos) << reply.message;
    reply = control.Execute({"rumble", {{"device", "fake:kbd"}}});
    EXPECT_EQ(reply.error, "unavailable");
    EXPECT_NE(reply.message.find("no motors"), std::string::npos) << reply.message;
    EXPECT_EQ(control.Execute({"rumble", {}}).error, "bad-request") << "rumble needs a device";
    EXPECT_EQ(control.Execute({"rumble", {{"device", "fake:9"}}}).error, "unknown-device");
    EXPECT_EQ(control.Execute({"haptics", {{"device", "fake:9"}}}).error, "unknown-device");
    EXPECT_EQ(control.Execute({"haptics", {{"effect", "low"}}}).error, "bad-request") << "effect is rumble's";
    service.Stop();
}

/// devices carries what the backend says on every surface: the notice (absent when nothing is missing), the battery
/// ({known, text}, the level only when there is one) and whether the light can be set; light sets the colour through
/// the backend, or says why not
TEST(HostInputControl_Test, DevicesShowNoticeBatteryAndLight_LightSetsTheColour)
{
    FakeOwner owner(TestPathHelper::GetUniqueTestScratchPath("host-devinfo"));
    HostInputControl control(owner);
    const HostDeviceInfo pad{"fake:1", "Pad", "dualsense", "playstation", "fake"};
    const HostDeviceInfo plain{"fake:2", "Plain", "generic", "generic", "fake"};
    const HostDeviceInfo keyboard{"fake:kbd", "Keyboard", "keyboard", "keyboard", "fake"};
    owner.SetDevices({pad, plain, keyboard});
    EXPECT_EQ(control.Execute({"light", {{"device", "fake:1"}, {"color", "#ff0000"}}}).error, "unavailable")
        << "no host output without a service";

    HostInputService service;
    auto owned = std::make_unique<FakeBackend>();
    FakeBackend* fake = owned.get();
    std::string reason;
    ASSERT_TRUE(service.AddBackend(std::move(owned), reason)) << reason;
    fake->SetNotice("fake:1", "Install the udev rule");
    fake->SetBattery("fake:1", {true, 80, false, false, false});
    fake->SetHasLight("fake:1", true);
    ASSERT_TRUE(fake->Connect(pad));
    ASSERT_TRUE(fake->Connect(plain));
    ASSERT_TRUE(fake->Connect(keyboard));
    owner.input = &service;

    HostReply reply = control.Execute({"devices", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const JsonValue* first = FindItem(*reply.body.Find("devices"), "id", "fake:1");
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->Find("notice")->AsString(), "Install the udev rule");
    EXPECT_EQ(first->Find("battery")->Dump(),
              R"({"known":true,"level":80,"coarse":false,"charging":false,"wired":false,"text":"80 %"})");
    EXPECT_EQ(first->Find("light")->Dump(), R"({"available":true})");
    const JsonValue* second = FindItem(*reply.body.Find("devices"), "id", "fake:2");
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->Find("notice"), nullptr) << "no notice when nothing is missing";
    EXPECT_EQ(second->Find("battery")->Dump(), R"({"known":false,"text":"unknown"})") << "honest: unknown";
    EXPECT_FALSE(second->Find("light")->Find("available")->AsBool());
    EXPECT_EQ(second->Find("light")->Find("reason")->AsString(), "The fake device has no light");
    const JsonValue* keys = FindItem(*reply.body.Find("devices"), "id", "fake:kbd");
    ASSERT_NE(keys, nullptr);
    EXPECT_EQ(keys->Find("light")->Find("reason")->AsString(), "The emulator sets no light on keyboards and mice");

    // A changed battery shows at the next read: the backend's copy, no device round trip
    fake->SetBattery("fake:1", {true, -1, false, true, true});
    reply = control.Execute({"devices", {}});
    EXPECT_EQ(FindItem(*reply.body.Find("devices"), "id", "fake:1")->Find("battery")->Find("text")->AsString(),
              "charging");

    reply = control.Execute({"light", {{"device", "fake:1"}, {"color", "#FF8000"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("color")->AsString(), "#ff8000");
    EXPECT_EQ(reply.message, "light #ff8000 on Pad");
    reply = control.Execute({"light", {{"device", "fake:1"}, {"color", "0,0,255"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    reply = control.Execute({"light", {{"device", "fake:1"}, {"color", "off"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.message, "light off on Pad");
    const std::vector<LightColor> lights = fake->Lights("fake:1");
    ASSERT_EQ(lights.size(), 3u);
    EXPECT_EQ(lights[0], (LightColor{255, 128, 0}));
    EXPECT_EQ(lights[1], (LightColor{0, 0, 255}));
    EXPECT_EQ(lights[2], LightColor{});

    reply = control.Execute({"light", {{"device", "fake:2"}, {"color", "#ff0000"}}});
    EXPECT_EQ(reply.error, "unavailable");
    EXPECT_EQ(reply.message, "Plain: The fake device has no light");
    EXPECT_EQ(control.Execute({"light", {{"device", "fake:1"}, {"color", "orange"}}}).error, "bad-request");
    EXPECT_EQ(control.Execute({"light", {{"color", "off"}}}).error, "bad-request") << "light needs a device";
    EXPECT_EQ(control.Execute({"light", {{"device", "fake:9"}, {"color", "off"}}}).error, "unknown-device");
    EXPECT_EQ(control.Execute({"light", {{"device", "fake:1"}, {"effect", "x"}}}).error, "bad-request")
        << "an option light does not take";
    EXPECT_EQ(fake->Lights("fake:1").size(), 3u) << "nothing reached the pad on a refusal";
    service.Stop();
}

/// C10: role and pin through the router, identify rumbles and blinks (and the light goes back), probe lists the
/// backends with the devices they found
TEST(HostInputControl_Test, RolePinIdentifyAndProbe)
{
    FakeOwner owner(TestPathHelper::GetUniqueTestScratchPath("host-role"));
    HostInputControl control(owner);
    const HostDeviceInfo pad{"fake:1", "Pad", "dualsense", "playstation", "fake"};
    const HostDeviceInfo keyboard{"fake:kbd", "Keyboard", "keyboard", "keyboard", "fake"};
    owner.SetDevices({pad, keyboard});
    HostInputService service;
    auto owned = std::make_unique<FakeBackend>();
    FakeBackend* fake = owned.get();
    std::string reason;
    ASSERT_TRUE(service.AddBackend(std::move(owned), reason)) << reason;
    fake->SetHasLight("fake:1", true);
    ASSERT_TRUE(fake->Connect(pad));
    ASSERT_TRUE(fake->Connect(keyboard));
    owner.input = &service;

    HostReply reply = control.Execute({"role", {{"device", "fake:1"}, {"role", "debugger-remote"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(service.Router().Role("fake:1"), DeviceRole::DebuggerRemote);
    EXPECT_EQ(control.Execute({"role", {{"device", "fake:1"}, {"role", "boss"}}}).error, "bad-request");
    EXPECT_EQ(control.Execute({"role", {{"device", "fake:9"}, {"role", "player"}}}).error, "unknown-device");

    reply = control.Execute({"pin", {{"device", "fake:1"}, {"pin", "pinned:emu-2"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.message, "Pad drives emulator emu-2 only");
    std::string pinned;
    EXPECT_EQ(service.Router().GetInstanceMode("fake:1", &pinned), InstanceMode::Pinned);
    EXPECT_EQ(pinned, "emu-2");
    EXPECT_EQ(control.Execute({"pin", {{"device", "fake:1"}, {"pin", "pinned:"}}}).error, "bad-request");
    reply = control.Execute({"devices", {}});
    const JsonValue* item = FindItem(*reply.body.Find("devices"), "id", "fake:1");
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->Find("pin")->AsString(), "pinned:emu-2");
    EXPECT_EQ(item->Find("role")->AsString(), "debugger-remote");
    ASSERT_TRUE(control.Execute({"pin", {{"device", "fake:1"}, {"pin", "all"}}}).Ok());
    EXPECT_EQ(service.Router().GetInstanceMode("fake:1"), InstanceMode::All);

    // Identify: the light goes white and back to the colour it had, the motors pulse (the blink cut to 5 ms here)
    service.SetIdentifyBlinkMs(5);
    ASSERT_TRUE(control.Execute({"light", {{"device", "fake:1"}, {"color", "#0000ff"}}}).Ok());
    reply = control.Execute({"identify", {{"device", "fake:1"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(reply.body.Find("rumble")->AsBool());
    EXPECT_TRUE(reply.body.Find("light")->AsBool());
    EXPECT_EQ(reply.message, "Pad: rumbled and blinked its light for 300 ms");
    EXPECT_GT(fake->Rumble("fake:1").low, 0.0f);
    std::vector<LightColor> lights = fake->Lights("fake:1");
    ASSERT_GE(lights.size(), 2u) << "the blink (the timer may have put it back already)";
    EXPECT_EQ(lights[1], (LightColor{255, 255, 255}));
    reply = control.Execute({"identify", {{"device", "fake:kbd"}}});
    EXPECT_EQ(reply.error, "unavailable") << "a keyboard has neither";

    reply = control.Execute({"probe", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    const JsonValue& backend = reply.body.Find("backends")->Items().at(0);
    EXPECT_EQ(backend.Find("name")->AsString(), "fake");
    EXPECT_TRUE(backend.Find("running")->AsBool());
    EXPECT_EQ(backend.Find("found")->Items().size(), 2u);
    EXPECT_NE(reply.body.Find("user_devices")->AsString().find("devices.user.json"), std::string::npos);

    // The light goes back on the service's timer, after the blink's host time
    ASSERT_TRUE(TestWait::For([&] { return fake->Lights("fake:1").size() == 3; }, std::chrono::milliseconds(2000)));
    EXPECT_EQ(fake->Lights("fake:1")[2], (LightColor{0, 0, 255})) << "back to the colour it had";
    service.Stop();
}

/// C10: the database looks up a VID / PID, a GUID or a device; an import writes a user family the device then uses;
/// the learn wizard as data, start to finish, saved in gamecontrollerdb form and applied at once
TEST(HostInputControl_Test, DatabaseImportAndLearn)
{
    namespace fs = std::filesystem;
    const fs::path root = TestPathHelper::GetUniqueTestScratchPath("host-learn");
    std::error_code ec;
    fs::remove_all(root, ec);   // a repeated run in this process left its files
    std::string error;
    ASSERT_TRUE(DeviceDatabase::SetUser("", error)) << "no user layer from an earlier test";
    FakeOwner owner((root / "profiles").string());
    HostInputControl control(owner);
    const HostDeviceInfo pad{"usb:1234:5678:0100:s1", "USB Gamepad", "generic", "generic", "fake"};
    owner.SetDevices({pad});

    HostReply reply = control.Execute({"database", {{"vidpid", "045e:0b00"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("match")->Find("family")->AsString(), "xbox-elite-2") << "built in, no service needed";
    EXPECT_EQ(reply.body.Find("match")->Find("step")->AsString(), "exact") << "no version range on the family";
    reply = control.Execute({"database", {{"guid", "030000005e040000000b000017050000"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("match")->Find("family")->AsString(), "xbox-elite-2");
    reply = control.Execute({"database", {}});
    ASSERT_TRUE(reply.Ok()) << "no key: the summary";
    EXPECT_GT(reply.body.Find("families")->AsNumber(), 0.0);
    EXPECT_EQ(control.Execute({"database", {{"vidpid", "045e:0b00"}, {"family", "dualsense"}}}).error, "bad-request");
    EXPECT_EQ(control.Execute({"database", {{"vidpid", "nope"}}}).error, "bad-request");

    HostInputService service;
    auto owned = std::make_unique<FakeBackend>();
    FakeBackend* fake = owned.get();
    std::string reason;
    ASSERT_TRUE(service.AddBackend(std::move(owned), reason)) << reason;
    ASSERT_TRUE(fake->Connect(pad));
    owner.input = &service;
    reply = control.Execute({"database", {{"device", pad.id}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("match")->Find("step")->AsString(), "unknown");

    // An import without save shows what it would write
    const std::string line = "03000000341200007856000000010000,USB Gamepad,a:b2,b:b1,platform:Mac OS X,";
    reply = control.Execute({"database_import", {{"text", line}, {"save", "false"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_FALSE(reply.body.Find("saved")->AsBool());
    EXPECT_FALSE(fs::exists(root / "devices.user.json"));
    reply = control.Execute({"database_import", {{"text", line}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("family")->AsString(), "user-12345678");
    EXPECT_TRUE(fs::exists(root / "devices.user.json"));
    ASSERT_EQ(service.ControlMap(pad.id).size(), 2u) << "the connected device takes the map at once";
    ASSERT_TRUE(fake->Press(pad.id, "button.2"));
    EXPECT_EQ(service.Live(pad.id).at("south"), 1.0f) << "button.2 reports as south too";
    ASSERT_TRUE(fake->Release(pad.id, "button.2"));
    EXPECT_EQ(control.Execute({"database", {{"device", pad.id}}}).body.Find("match")->Find("family")->AsString(),
              "user-12345678");
    EXPECT_EQ(control.Execute({"database_import", {{"text", "garbage"}}}).error, "bad-request");

    // The learn wizard: its events answer the prompts and reach nothing else
    reply = control.Execute({"learn", {{"device", pad.id}, {"step", "start"}, {"controls", "dpad.up,south,east"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("control")->AsString(), "dpad.up");
    EXPECT_EQ(reply.body.Find("prompt")->AsString(), "Press Up");
    ASSERT_TRUE(fake->Set(pad.id, "lstick.y", -1.0f));  // the device itself
    reply = control.Execute({"learn", {{"device", pad.id}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("map")->Find("dpad.up")->AsString(), "lstick.y-");
    EXPECT_TRUE(reply.body.Find("waiting_for_release")->AsBool());
    ASSERT_TRUE(fake->Set(pad.id, "lstick.y", 0.0f));
    reply = control.Execute({"learn", {{"device", pad.id}, {"step", "sample"}, {"control", "button.5"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(reply.body.Find("answered")->AsBool()) << "a scripted press answers as the device's would";
    EXPECT_EQ(reply.body.Find("control")->AsString(), "east");
    control.Execute({"learn", {{"device", pad.id}, {"step", "sample"}, {"control", "button.5"}, {"value", "0"}}});
    reply = control.Execute({"learn", {{"device", pad.id}, {"step", "skip"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(reply.body.Find("done")->AsBool());
    EXPECT_EQ(control.Execute({"learn", {{"device", pad.id}, {"step", "jump"}}}).error, "bad-request");

    reply = control.Execute({"learn", {{"device", pad.id}, {"step", "finish"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(reply.body.Find("saved")->AsBool());
    EXPECT_EQ(reply.body.Find("map")->Dump(), R"({"dpad.up":"lstick.y-","south":"button.5"})");
    EXPECT_EQ(reply.body.Find("gamecontrollerdb")->AsString(),
              "03000000341200007856000000010000,USB Gamepad,a:b5,dpup:-a1,");
    EXPECT_EQ(control.Execute({"learn", {{"device", pad.id}}}).error, "bad-request") << "the session ended";
    ASSERT_TRUE(fake->Press(pad.id, "button.5"));
    EXPECT_EQ(service.Live(pad.id).at("south"), 1.0f) << "the learned map applies at once (it replaced the import)";
    ASSERT_TRUE(fake->Release(pad.id, "button.5"));

    // A new start of the process reads it back
    std::ifstream file(root / "devices.user.json");
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    DeviceDatabase::SetUser("", error);
    HostInputService again;
    again.OnDeviceAdded(pad);
    EXPECT_TRUE(again.ControlMap(pad.id).empty()) << "no user layer, no map";
    ASSERT_TRUE(DeviceDatabase::SetUser(text, error)) << error;
    HostInputService third;
    third.OnDeviceAdded(pad);
    EXPECT_EQ(third.ControlMap(pad.id).size(), 2u);
    DeviceDatabase::SetUser("", error);
    service.Stop();
}

/// C6 / D7 / H-3: match gives the game profiles a program's signatures choose (by path through the owner, by
/// signatures given, or the loaded program), the one chosen and what comes next; context shows them for the loaded one
TEST(HostInputControl_Test, MatchBySignatures)
{
    FakeOwner owner(TestPathHelper::GetUniqueTestScratchPath("host-match"));
    HostInputControl control(owner);
    std::string error;
    ASSERT_TRUE(owner.Profiles().AddText("schema: 1\nkind: play\nid: user/game-tape\nmatch:\n"
                                         "  signatures: [\"tape:sha256:abcd\"]\nlayers:\n  play:\n"
                                         "    west: { key: X }\n",
                                         ProfileScope::User, error))
        << error;

    HostReply reply = control.Execute({"match", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(reply.body.Find("matches")->Items().empty()) << "nothing loaded";
    EXPECT_EQ(reply.body.Find("next")->AsString(), "port-reads") << "the heuristic decides";

    reply = control.Execute({"match", {{"signatures", "file:sha256:0001, tape:sha256:ABCD"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("profile")->AsString(), "user/game-tape");
    EXPECT_EQ(reply.body.Find("next")->AsString(), "game-profile");
    EXPECT_EQ(reply.body.Find("matches")->Items()[0].Find("how")->AsString(), "signature tape:sha256:abcd");
    EXPECT_EQ(reply.message, "user/game-tape (signature tape:sha256:abcd)");

    owner.signaturesOf["/games/elite.tzx"] = {"file:sha256:0002", "tape:sha256:abcd"};
    reply = control.Execute({"match", {{"path", "/games/elite.tzx"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("profile")->AsString(), "user/game-tape") << "a TZX of the same tape";
    reply = control.Execute({"match", {{"path", "/games/missing.tap"}}});
    EXPECT_FALSE(reply.Ok());
    EXPECT_NE(reply.message.find("missing.tap"), std::string::npos) << reply.message;
    EXPECT_FALSE(control.Execute({"match", {{"bogus", "1"}}}).Ok()) << "unknown options are refused";

    // The loaded program: context carries its signatures, the matches and where the haptics come from
    owner.SetProgram({"file:sha256:0003", "tape:sha256:abcd"});
    reply = control.Execute({"context", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    ASSERT_EQ(reply.body.Find("signatures")->Items().size(), 2u);
    ASSERT_EQ(reply.body.Find("game_matches")->Items().size(), 1u);
    EXPECT_EQ(reply.body.Find("game_matches")->Items()[0].Find("id")->AsString(), "user/game-tape");
    EXPECT_NE(reply.body.Find("haptics_reason"), nullptr);
    reply = control.Execute({"match", {}});
    EXPECT_EQ(reply.body.Find("profile")->AsString(), "user/game-tape") << "without options: the loaded program";
}

/// aliases lists the promoted devices' old ids (architecture.md §5) and whether the new one is here; unalias forgets
/// one, in the store and in aliases.yaml
TEST(HostInputControl_Test, AliasesListAndUnaliasForgets)
{
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("host-aliases");
    FakeOwner owner(dir);
    HostInputControl control(owner);
    HostReply listed = control.Execute({"aliases", {}});
    ASSERT_TRUE(listed.Ok()) << listed.message;
    EXPECT_TRUE(listed.body.Find("aliases")->Items().empty());
    EXPECT_EQ(listed.message, "no device aliases");

    ProfileStore& store = owner.Profiles();
    store.AddAlias("gc:dualsense:1", "bt:054c:0ce6:1");
    store.AddAlias("gc:xbox:2", "usb:045e:0b13:1");
    listed = control.Execute({"aliases", {}});
    ASSERT_TRUE(listed.Ok()) << listed.message;
    const JsonValue& aliases = *listed.body.Find("aliases");
    const JsonValue* dualSense = FindItem(aliases, "from", "gc:dualsense:1");
    ASSERT_NE(dualSense, nullptr);
    EXPECT_EQ(dualSense->Find("to")->AsString(), "bt:054c:0ce6:1");
    EXPECT_TRUE(dualSense->Find("connected")->AsBool());
    EXPECT_EQ(dualSense->Find("name")->AsString(), "DualSense");
    const JsonValue* xbox = FindItem(aliases, "from", "gc:xbox:2");
    ASSERT_NE(xbox, nullptr);
    EXPECT_FALSE(xbox->Find("connected")->AsBool());
    EXPECT_EQ(xbox->Find("name"), nullptr);

    EXPECT_EQ(control.Execute({"unalias", {}}).error, "bad-request");
    const HostReply unknown = control.Execute({"unalias", {{"id", "gc:none"}}});
    EXPECT_EQ(unknown.error, "unknown-alias");
    EXPECT_EQ(unknown.HttpStatus(), 404);

    const int before = owner.reapplied;
    const HostReply removed = control.Execute({"unalias", {{"id", "gc:dualsense:1"}}});
    ASSERT_TRUE(removed.Ok()) << removed.message;
    EXPECT_EQ(removed.body.Find("to")->AsString(), "bt:054c:0ce6:1");
    EXPECT_EQ(owner.reapplied, before + 1);
    EXPECT_EQ(store.Aliases().count("gc:dualsense:1"), 0u);
    ProfileStore reloaded;
    std::string error;
    ASSERT_TRUE(reloaded.LoadAliases(dir, error)) << error;
    EXPECT_EQ(reloaded.Aliases().size(), 1u) << "the file keeps only the other alias";
    EXPECT_EQ(reloaded.Aliases().count("gc:xbox:2"), 1u);
}

// The session trial (haptics.md §11): laid over the game haptics at once, read back, cleared; never written
TEST(HostInputControl_Test, HapticsTrialLaysOverAndClearsWithoutAFile)
{
    namespace fs = std::filesystem;
    const fs::path dir = TestPathHelper::GetUniqueTestScratchPath("haptics-trial");
    FakeOwner owner(dir.string());
    HostInputControl control(owner);

    HostReply reply = control.Execute({"haptics_trial", {}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_FALSE(reply.body.Find("active")->AsBool());

    reply = control.Execute({"haptics_trial",
                             {{"text", "events:\n  shot: { probe: exec, address: \"0x8366\" }\n"
                                       "haptics:\n  rules:\n    - { on: shot, play: shot }\n"}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_TRUE(reply.body.Find("active")->AsBool());
    ASSERT_EQ(reply.body.Find("sources")->Items().size(), 1u);
    EXPECT_EQ(reply.body.Find("sources")->Items()[0].AsString(), "shot");
    const JsonValue* sources = owner.Resolved().haptics.Find("sources");
    ASSERT_NE(sources, nullptr);
    EXPECT_NE(sources->Find("shot"), nullptr) << "applied at once";
    EXPECT_TRUE(!fs::exists(dir) || fs::is_empty(dir)) << "nothing written";

    reply = control.Execute({"haptics_trial", {{"text", "haptics: { rules: [ { on: nobody, play: hit } ] }"}}});
    EXPECT_EQ(reply.error, "bad-request");
    EXPECT_TRUE(control.Execute({"haptics_trial", {}}).body.Find("active")->AsBool()) << "a refused one keeps the last";
    EXPECT_EQ(control.Execute({"haptics_trial", {{"text", "x"}, {"clear", ""}}}).error, "bad-request");

    reply = control.Execute({"haptics_trial", {{"clear", ""}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_FALSE(reply.body.Find("active")->AsBool());
    EXPECT_TRUE(owner.Resolved().haptics.IsNull() || owner.Resolved().haptics.Find("sources") == nullptr ||
                owner.Resolved().haptics.Find("sources")->Find("shot") == nullptr);
}

TEST(HostInputControl_Test, BindingsResolveDownToTheMatrixKeysWithTheirRules)
{
    // bindings tells, per binding, the rule that put it there and what it drives now for each device: the player
    // connector (and a keyboard joystick's matrix keys), the menu keys, the mouse button, each with its rule
    FakeOwner owner(TestPathHelper::GetUniqueTestScratchPath("host-bindings-resolved"));
    HostInputService service;
    owner.input = &service;
    const std::string pad = "bt:054c:0ce6:1";
    service.Router().SetPlayerConnector(pad, "keyjoy.1");
    std::string error;
    auto json = [&error](const char* text) {
        JsonValue value;
        EXPECT_TRUE(ParseJson(text, value, error)) << error;
        return value;
    };
    owner.machineInputs = json(R"({"instance": "emu-1", "machine": "pentagon", "ps2": false, "auto": null,
        "menu_keys": {"on": false, "rule": "off: no whole-keyboard scan seen"},
        "mouse_buttons": {"on": false, "rule": "off: no mouse decided"},
        "connectors": [{"id": "kempston", "device": "kempston-joystick", "fixed": false},
                       {"id": "keyjoy.1", "device": "sinclair-joystick", "fixed": false,
                        "keys": {"right": "7", "left": "6", "down": "8", "up": "9", "fire": "0"}}]})");
    HostInputControl control(owner);

    // The pad's own scope (the shipped DualSense profile gives its family one); without device= the bindings of
    // every device list the devices with no scope of their own
    HostReply reply = control.Execute({"bindings", {{"device", pad}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_EQ(reply.body.Find("machine")->Find("machine")->AsString(), "pentagon");
    const JsonValue* device = FindItem(*reply.body.Find("devices"), "id", pad);
    ASSERT_NE(device, nullptr);
    EXPECT_EQ(device->Find("player_connector")->AsString(), "keyjoy.1");
    const JsonValue* dpad = FindItem(*reply.body.Find("bindings"), "control", "dpad.*");
    ASSERT_NE(dpad, nullptr);
    EXPECT_NE(dpad->Find("rule")->AsString().find("builtin/play/pad-default"), std::string::npos)
        << dpad->Find("rule")->AsString();
    const JsonValue& outputs = *FindItem(*dpad->Find("resolved"), "device", pad)->Find("outputs");
    ASSERT_EQ(outputs.Items().size(), 1u) << outputs.Dump();
    EXPECT_EQ(outputs.Items()[0].Find("connector")->AsString(), "keyjoy.1");
    EXPECT_EQ(outputs.Items()[0].Find("device")->AsString(), "sinclair-joystick");
    EXPECT_EQ(outputs.Items()[0].Find("keys")->Dump(), R"({"right":"7","left":"6","down":"8","up":"9"})");
    const JsonValue* north = FindItem(*reply.body.Find("bindings"), "control", "north");
    ASSERT_NE(north, nullptr);
    // The fake owner's machine is a Next: its MD pad profile binds north to the pad's Y, which a Sinclair joystick
    // has no key for
    EXPECT_NE(north->Find("rule")->AsString().find("next-md-pad"), std::string::npos) << north->Find("rule")->AsString();
    const JsonValue& y = FindItem(*north->Find("resolved"), "device", pad)->Find("outputs")->Items()[0];
    EXPECT_EQ(y.Find("controls")->Dump(), R"(["y"])");
    EXPECT_EQ(y.Find("keys")->Dump(), "{}");

    // A pointer menu (the ZX-Evo service ROM): menu keys and mouse buttons on; the menu keys replace the keyboard
    // joystick, fire clicks instead of ENTER
    owner.machineInputs.Set("menu_keys", json(R"({"on": true, "rule": "on: a pointer menu scans the whole keyboard"})"));
    owner.machineInputs.Set("mouse_buttons", json(R"({"on": true, "rule": "on: the auto decision Kempston mouse"})"));
    owner.machineInputs.Set("ps2", JsonValue::Bool(true));
    reply = control.Execute({"bindings", {{"device", pad}}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    dpad = FindItem(*reply.body.Find("bindings"), "control", "dpad.*");
    const JsonValue& menu = *FindItem(*dpad->Find("resolved"), "device", pad)->Find("outputs");
    ASSERT_EQ(menu.Items().size(), 1u) << menu.Dump();
    EXPECT_EQ(menu.Items()[0].Find("to")->AsString(), "keys");
    EXPECT_EQ(menu.Items()[0].Find("keys")->Dump(),
              R"({"right":"caps+8","left":"caps+5","down":"caps+6","up":"caps+7"})");
    EXPECT_TRUE(menu.Items()[0].Find("ps2")->AsBool());
    EXPECT_NE(menu.Items()[0].Find("rule")->AsString().find("pointer menu"), std::string::npos);
    const JsonValue* south = FindItem(*reply.body.Find("bindings"), "control", "south");
    const JsonValue& fire = *FindItem(*south->Find("resolved"), "device", pad)->Find("outputs");
    ASSERT_EQ(fire.Items().size(), 1u) << fire.Dump();
    EXPECT_EQ(fire.Items()[0].Find("to")->AsString(), "mouse");
    EXPECT_EQ(fire.Items()[0].Find("button")->AsString(), "left");
    EXPECT_NE(fire.Items()[0].Find("rule")->AsString().find("Kempston mouse"), std::string::npos);
}
