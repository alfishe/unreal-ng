/// @file hapticprofile_test.cpp
/// @brief H3 (haptics.md §5-§7): a game profile's `haptics` section parses and refuses what it cannot do yet, its
/// frame probes fire on what they watch (Haptics_ProbeWriteDecreased of §12), and its rules play the library effects.
/// A play profile's `events:` are its sources too, and they report the game's events without a device.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "haptics/hapticmixer.h"
#include "_helpers/fixedmixerclock.h"
#include "haptics/hapticprofile.h"
#include "haptics/profilehaptics.h"
#include "profiles/profile.h"

using namespace controllers;

namespace
{
const char* const kGame = R"({
  "schema": 1, "kind": "play", "id": "game/haptic-test",
  "match": { "file_sha256": ["00"] },
  "haptics": {
    "sources": {
      "boom":  { "filter": "ay-envelope", "source": "ay:0" },
      "died":  { "probe": "write", "address": "0x5f20", "when": "decreased" },
      "speed": { "probe": "value", "address": "page:7:0xc010", "scale": 1.0 }
    },
    "rules": [
      { "on": "boom", "play": "explosion" },
      { "on": "died", "play": "life-lost", "target": "trigger.right|handle.high" },
      { "on": "speed", "play": "engine" }
    ]
  }
})";

HapticProfile ParseGame()
{
    Profile profile;
    std::string error;
    EXPECT_TRUE(ParseProfile(kGame, profile, error)) << error;
    HapticProfile haptics;
    EXPECT_TRUE(ParseHapticProfile(profile.haptics, haptics, error)) << error;
    return haptics;
}

HapticFrame Frame(uint8_t lives, uint8_t speed)
{
    HapticFrame frame;
    frame.watchCount = 2;
    frame.watched[0] = lives;
    frame.watched[1] = speed;
    return frame;
}
}  // namespace

TEST(HapticProfile_Test, ParsesAndRefusesWhatItCannotDo)
{
    const HapticProfile haptics = ParseGame();
    ASSERT_EQ(haptics.sources.size(), 3u);
    EXPECT_EQ(haptics.sources[1].address, 0x5f20);
    EXPECT_EQ(haptics.sources[2].page, 7) << "a page-qualified probe";
    EXPECT_EQ(haptics.sources[2].address, 0x0010) << "the offset in the page";
    ASSERT_EQ(haptics.rules.size(), 3u);
    EXPECT_EQ(haptics.rules[1].target, kTriggerRight) << "the first of the fallbacks";

    struct Bad
    {
        const char* section;
        const char* reason;
    };
    const Bad bad[] = {
        {R"({"sources": {"s": {"probe": "peek", "address": 1}}})", "probe 'peek' unknown"},
        {R"({"sources": {"s": {"filter": "highband"}}})", "unknown"},
        {R"({"sources": {"s": {"probe": "write"}}})", "'address' is required"},
        {R"({"sources": {"s": {"filter": "ay-noise"}}, "rules": [{"on": "t", "play": "tick"}]})", "names no source"},
        {R"({"sources": {"s": {"filter": "ay-noise"}}, "rules": [{"on": "s", "play": "boing"}]})", "'play' 'boing'"},
        {R"({"sources": {"s": {"probe": "write", "address": 1, "word": true}}})", "on a value probe"},
        {R"({"sources": {"s": {"probe": "value", "address": "0xFFFF", "word": true}}})", "second byte"},
        {R"({"source": {}})", "unknown field"},
        {R"({"sources": {"s": {"probe": "exec", "address": 1, "if": "A =="}}})", "'if' the condition ends after '==': a value is missing at column 5"},
        {R"({"sources": {"s": {"probe": "write", "address": 1, "each_write": true, "if": "RD == 1"}}})",
         "RD (the address read) exists only on"},
        {R"({"sources": {"s": {"probe": "value", "address": 1, "if": "VAL == 1"}}})", "VAL (the value read or written) exists only on"},
        {R"({"sources": {"s": {"probe": "value", "address": 1, "if": 7}}})", "'if'"},
    };
    for (const Bad& entry : bad)
    {
        JsonValue section;
        std::string error;
        ASSERT_TRUE(ParseJson(entry.section, section, error)) << error;
        HapticProfile haptics;
        EXPECT_FALSE(ParseHapticProfile(section, haptics, error)) << entry.section;
        EXPECT_NE(error.find(entry.reason), std::string::npos) << error;
    }

    Profile profile;
    std::string error;
    std::string text = kGame;
    text.replace(text.find("\"decreased\""), 11, "\"sometimes\"");
    EXPECT_FALSE(ParseProfile(text, profile, error)) << "the profile refuses a bad haptics section";
    EXPECT_NE(error.find("haptics.sources.died"), std::string::npos) << error;
}

TEST(HapticProfile_Test, Rule_PlayerPlaysOnTheNthPadOnly)
{
    std::vector<std::pair<HostDeviceId, RumbleLevels>> writes;
    HapticMixer mixer(
        [&writes](const HostDeviceId& device, const RumbleLevels& levels) {
            writes.emplace_back(device, levels);
            return true;
        },
        false, FixedMixerClock());
    const char* text = R"({"sources": {"died": {"probe": "write", "address": "0x5f20", "when": "decreased"}},
        "rules": [{"on": "died", "play": "life-lost", "player": 2}]})";
    JsonValue section;
    std::string error;
    ASSERT_TRUE(ParseJson(text, section, error)) << error;
    HapticProfile haptics;
    ASSERT_TRUE(ParseHapticProfile(section, haptics, error)) << error;
    EXPECT_EQ(haptics.rules[0].player, 2);
    for (const char* bad : {R"("player": 9)", R"("player": 1.5)", R"("player": -1)"})
    {
        const std::string wrong = std::string(R"({"sources": {"d": {"probe": "write", "address": 1}},
            "rules": [{"on": "d", "play": "tick", )") + bad + "}]}";
        ASSERT_TRUE(ParseJson(wrong, section, error)) << error;
        HapticProfile refused;
        EXPECT_FALSE(ParseHapticProfile(section, refused, error)) << bad;
        EXPECT_NE(error.find("'player'"), std::string::npos) << error;
    }

    ProfileHaptics feed(
        haptics, "game/two-players", mixer, [] { return std::vector<HostDeviceId>{"first", "second"}; }, nullptr,
        [](const HostDeviceId& device) { return device == "first" ? 1 : 2; });
    feed.OnHapticFrame(Frame(3, 0));
    feed.OnHapticFrame(Frame(2, 0));
    EXPECT_EQ(mixer.Written("first"), RumbleLevels{}) << "the rule is the second player's";
    EXPECT_GT(mixer.Written("second").low, 0.0f) << "life-lost on the handle motors";
}

TEST(HapticProfile_Test, Haptics_ProbeWriteDecreased)
{
    std::vector<std::pair<HostDeviceId, RumbleLevels>> writes;
    HapticMixer mixer(
        [&writes](const HostDeviceId& device, const RumbleLevels& levels) {
            writes.emplace_back(device, levels);
            return true;
        },
        false, FixedMixerClock());
    ProfileHaptics feed(ParseGame(), "game/haptic-test", mixer, [] { return std::vector<HostDeviceId>{"pad"}; });
    const std::vector<HapticWatch> watches = feed.Watches();
    ASSERT_EQ(watches.size(), 2u) << "the probes ask the core for their bytes";
    EXPECT_EQ(watches[0].address, 0x5f20);
    EXPECT_EQ(watches[1].page, 7);

    feed.OnHapticFrame(Frame(3, 0));
    EXPECT_EQ(mixer.Written("pad"), RumbleLevels{}) << "the first frame only learns the byte";
    feed.OnHapticFrame(Frame(4, 0));
    EXPECT_EQ(mixer.Written("pad"), RumbleLevels{}) << "an increase is not a death";
    feed.OnHapticFrame(Frame(3, 0));
    EXPECT_EQ(mixer.Written("pad").rightTrigger, 1.0f) << "decreased: life-lost on the right trigger";
    EXPECT_EQ(mixer.Written("pad").low, 0.0f) << "only the target";
    mixer.StopAll();
    feed.OnHapticFrame(Frame(3, 0));
    EXPECT_EQ(mixer.Written("pad"), RumbleLevels{}) << "fires once per decrement";

    feed.OnHapticFrame(Frame(3, 255));
    EXPECT_FLOAT_EQ(mixer.Written("pad").low, 0.5f) << "a value probe scales the engine";
    mixer.StopAll();

    HapticFrame boom = Frame(3, 0);
    boom.ayCount = 1;
    boom.ay[0].envelopeRestarts = 1;
    boom.ay[0].envelopeUsed = true;
    boom.ay[0].envelopeShape = 0x09;
    feed.OnHapticFrame(boom);
    mixer.Tick(FixedMixerTime() + std::chrono::milliseconds(6));
    EXPECT_GT(mixer.Written("pad").low, 0.9f) << "an envelope boom plays the explosion, past its 5 ms attack";
    bool fired = false;
    for (const auto& [name, level] : feed.SourceLevels())
        fired = fired || (name == "boom" && level == 1.0f);
    EXPECT_TRUE(fired) << "the Haptics tab sees the source fire";
}

// `cpu: esp` (haptics.md §5): a frame-end probe of the app the ESP32 runs (DOOM-VDAC4), by its ELF image's address
TEST(HapticProfile_Test, EspProbesWatchTheAppByItsImageAddress)
{
    JsonValue section;
    std::string error;
    ASSERT_TRUE(ParseJson(R"({"sources": {
        "hurt":  {"probe": "write", "cpu": "esp", "address": "0x3fc9a2e4", "when": "increased"},
        "speed": {"probe": "value", "cpu": "esp", "address": 1073741824, "word": true},
        "lives": {"probe": "write", "cpu": "main", "address": "0x5f20"}},
      "rules": [{"on": "hurt", "play": "hit"}]})",
                          section, error))
        << error;
    HapticProfile haptics;
    ASSERT_TRUE(ParseHapticProfile(section, haptics, error)) << error;
    const HapticSource* hurt = haptics.Find("hurt");
    ASSERT_NE(hurt, nullptr);
    EXPECT_TRUE(hurt->esp);
    EXPECT_EQ(hurt->espAddress, 0x3fc9a2e4u) << "the full 32-bit address, no page";
    EXPECT_FALSE(haptics.Find("lives")->esp) << "cpu: main is the machine's CPU";

    HapticMixer mixer([](const HostDeviceId&, const RumbleLevels&) { return true; }, false, FixedMixerClock());
    ProfileHaptics feed(haptics, "game/esp-test", mixer, [] { return std::vector<HostDeviceId>{"pad"}; });
    std::vector<HapticWatch> watches = feed.Watches();
    std::sort(watches.begin(), watches.end(), [](const HapticWatch& a, const HapticWatch& b) {
        return a.esp != b.esp ? a.esp : a.espAddress < b.espAddress;
    });
    ASSERT_EQ(watches.size(), 4u) << "hurt, the word's two bytes, lives";
    EXPECT_TRUE(watches[0].esp);
    EXPECT_EQ(watches[0].espAddress, 0x3fc9a2e4u);
    EXPECT_EQ(watches[1].espAddress, 0x40000000u);
    EXPECT_EQ(watches[2].espAddress, 0x40000001u) << "the word's second byte";
    EXPECT_FALSE(watches[3].esp);
    EXPECT_EQ(watches[3].address, 0x5f20);

    const char* const bad[][2] = {
        {R"({"sources": {"s": {"probe": "exec", "cpu": "esp", "address": "0x42001000"}}})", "frame-end probes only"},
        {R"({"sources": {"s": {"probe": "write", "cpu": "esp", "each_write": true, "address": 4}}})",
         "frame-end probes only"},
        {R"({"sources": {"s": {"probe": "value", "cpu": "esp", "address": 4, "if": "A == 1"}}})", "main CPU"},
        {R"({"sources": {"s": {"probe": "value", "cpu": "esp"}}})", "ELF image"},
        {R"({"sources": {"s": {"probe": "value", "cpu": "gs", "address": 4}}})", "'cpu' is main or esp"},
    };
    for (const auto& entry : bad)
    {
        ASSERT_TRUE(ParseJson(entry[0], section, error)) << error;
        HapticProfile refused;
        EXPECT_FALSE(ParseHapticProfile(section, refused, error)) << entry[0];
        EXPECT_NE(error.find(entry[1]), std::string::npos) << error;
    }
}

// Sources on one byte share its watch (Quake II: seven `==` tests of the gun frame); more than kMaxWatches distinct bytes
// is a parse error, not a source that silently never fires
TEST(HapticProfile_Test, SourcesOnOneByteShareItsWatch)
{
    std::string text = R"({"sources": {
        "fire5": {"probe": "write", "cpu": "esp", "address": "0x11c128", "when": "==", "value": 5},
        "fire6": {"probe": "write", "cpu": "esp", "address": "0x11c128", "when": "==", "value": 6},
        "ammo":  {"probe": "write", "cpu": "esp", "address": "0x11c14a", "when": "decreased"})";
    for (int index = 0; index < 14; index++)
        text += ",\"b" + std::to_string(index) + "\": {\"probe\": \"value\", \"cpu\": \"esp\", \"address\": " +
                std::to_string(0x2000 + index) + "}";
    const std::string rules = R"(}, "rules": [{"on": "fire5", "play": "shot"}, {"on": "fire6", "play": "thump"}]})";
    JsonValue section;
    std::string error;
    ASSERT_TRUE(ParseJson(text + rules, section, error)) << error;
    HapticProfile haptics;
    ASSERT_TRUE(ParseHapticProfile(section, haptics, error)) << error << ": 17 sources, 16 distinct bytes";

    HapticMixer mixer([](const HostDeviceId&, const RumbleLevels&) { return true; }, false, FixedMixerClock());
    ProfileHaptics feed(haptics, "game/shared", mixer, [] { return std::vector<HostDeviceId>{"pad"}; });
    const std::vector<HapticWatch> watches = feed.Watches();
    ASSERT_EQ(watches.size(), 16u) << "fire5 and fire6 read one byte";
    size_t gun = watches.size();
    for (size_t index = 0; index < watches.size(); index++)
        if (watches[index].espAddress == 0x11c128u)
            gun = index;
    ASSERT_LT(gun, watches.size());
    HapticFrame frame;
    frame.watchCount = 16;
    feed.OnHapticFrame(frame);
    frame.watched[gun] = 6;
    feed.OnHapticFrame(frame);
    float fire5 = -1, fire6 = -1;
    for (const auto& [name, level] : feed.SourceLevels())
    {
        if (name == "fire5")
            fire5 = level;
        if (name == "fire6")
            fire6 = level;
    }
    EXPECT_EQ(fire5, 0.0f) << "the shared byte is 6, not 5";
    EXPECT_EQ(fire6, 1.0f) << "the second source on the byte still fires";

    ASSERT_TRUE(ParseJson(text + R"(, "b14": {"probe": "value", "cpu": "esp", "address": 16384})" + rules, section,
                          error))
        << error;
    HapticProfile refused;
    EXPECT_FALSE(ParseHapticProfile(section, refused, error)) << "17 distinct bytes";
    EXPECT_NE(error.find("17 different bytes, at most 16"), std::string::npos) << error;
}

TEST(HapticProfile_Test, EventsAreTheSourcesOfTheHaptics)
{
    // A play profile's `events:` (breakpoint taps README.md §7) are haptics sources: the rules name them, beside the
    // ones written under haptics.sources
    const char* const text = R"({
      "schema": 1, "kind": "play", "id": "game/events-test",
      "match": { "file_sha256": ["00"] },
      "events": { "jump": { "probe": "exec", "address": "0x795A" }, "lives": { "probe": "value", "address": "0x767F" } },
      "haptics": {
        "sources": { "boom": { "filter": "ay-envelope" } },
        "rules": [ { "on": "jump", "play": "tick" }, { "on": "boom", "play": "explosion" } ]
      }
    })";
    Profile profile;
    std::string error;
    ASSERT_TRUE(ParseProfile(text, profile, error)) << error;
    HapticProfile haptics;
    ASSERT_TRUE(ParseHapticProfile(profile.haptics, haptics, error)) << error;
    ASSERT_EQ(haptics.sources.size(), 3u);
    std::vector<std::string> names;
    for (const HapticSource& source : haptics.sources)
        names.push_back(source.name);
    EXPECT_NE(std::find(names.begin(), names.end(), "jump"), names.end());
    EXPECT_NE(std::find(names.begin(), names.end(), "lives"), names.end());
    EXPECT_NE(std::find(names.begin(), names.end(), "boom"), names.end());

    // Events alone: the haptics section is made, with no rules
    const char* const alone = R"({"schema": 1, "kind": "play", "id": "game/events-only", "match": {"file_sha256": ["00"]},
      "events": {"died": {"probe": "exec", "address": "0x8B80"}}})";
    ASSERT_TRUE(ParseProfile(alone, profile, error)) << error;
    ASSERT_TRUE(ParseHapticProfile(profile.haptics, haptics, error)) << error;
    ASSERT_EQ(haptics.sources.size(), 1u);
    EXPECT_TRUE(haptics.rules.empty());

    std::string twice = text;
    twice.replace(twice.find("\"boom\""), 6, "\"jump\"");
    EXPECT_FALSE(ParseProfile(twice, profile, error));
    EXPECT_NE(error.find("also a haptics source"), std::string::npos) << error;
    EXPECT_FALSE(ParseProfile(R"({"schema": 1, "kind": "debug", "id": "debug/x", "events": {}})", profile, error));
    EXPECT_NE(error.find("play profile"), std::string::npos) << error;
}

TEST(HapticProfile_Test, GameEventsWithoutADevice)
{
    // The game's events come from the profile's sources with no device to play on: each frame's levels and watched
    // values; a hold (a replay or seek) reports nothing
    HapticMixer mixer([](const HostDeviceId&, const RumbleLevels&) { return true; }, false, FixedMixerClock());
    ProfileHaptics feed(ParseGame(), "game/haptic-test", mixer, [] { return std::vector<HostDeviceId>{}; });
    const std::vector<GameEventInfo> events = feed.GameEvents();
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(events[1].name, "died");
    EXPECT_FALSE(events[1].level) << "a write is an event";
    EXPECT_TRUE(events[2].level) << "a value is a level";
    EXPECT_EQ(feed.GameEventsProfile(), "game/haptic-test");

    GameEventFrame frame;
    EXPECT_FALSE(feed.TakeGameEvents(frame)) << "no frame evaluated yet";
    feed.OnHapticFrame(Frame(3, 0x40));  // the first frame learns the lives
    ASSERT_TRUE(feed.TakeGameEvents(frame));
    EXPECT_EQ(frame.fired & 2u, 0u);
    EXPECT_EQ(frame.value[1], 3);
    EXPECT_EQ(frame.value[2], 0x40);
    EXPECT_EQ(frame.value[0], -1) << "a sound source reads no byte";
    EXPECT_FALSE(feed.TakeGameEvents(frame)) << "taken once";

    frame = GameEventFrame{};
    feed.OnHapticFrame(Frame(2, 0x40));
    ASSERT_TRUE(feed.TakeGameEvents(frame));
    EXPECT_NE(frame.fired & 2u, 0u) << "died: the lives went down";
    EXPECT_EQ(frame.level[1], 1.0f);
    EXPECT_NE(frame.fired & 4u, 0u) << "a level above 0 counts as fired";

    feed.OnHapticHold(true);
    feed.OnHapticFrame(Frame(1, 0x40));
    EXPECT_FALSE(feed.TakeGameEvents(frame)) << "held: nothing to report";
}
