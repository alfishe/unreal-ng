/// @file windowdisplay_test.cpp
/// @brief The GUI window's display settings every automation surface reads and changes (WindowDisplay: WebAPI
/// /video/window, CLI `video window`, Lua / Python window_display(), MCP capture_media window_display): no window
/// headless, the words a change takes, the validation against the window's offer, the report.
///
/// No machine: the front end is a fake provider.

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "../../automation/windowdisplay.h"

namespace
{
/// A front end that keeps the settings and counts what it was asked to apply
class FakeDisplay : public IWindowViewProvider
{
public:
    WindowDisplaySettings settings;
    int applied = 0;

    FakeDisplay()
    {
        settings.backend = "software";
        settings.gpuAvailable = false;
        settings.crtProfile = "none";
        settings.crtProfiles = {"none", "basic", "crt-lottes", "shader:mine"};
        settings.blendingWeights = "equal";
        settings.emulatorId = "fake-id";
    }

    bool GrabWindowView(const std::string&, WindowViewGrab&, std::string& error) override
    {
        error = "not in this test";
        return false;
    }
    bool GetWindowDisplay(WindowDisplaySettings& out, std::string&) override
    {
        out = settings;
        return true;
    }
    bool SetWindowDisplay(const WindowDisplayChange& change, WindowDisplaySettings& out, std::string&) override
    {
        ++applied;
        if (change.gpu)
        {
            settings.gpu = *change.gpu;
            settings.backend = settings.gpu ? "gpu" : "software";
        }
        if (change.renderer)
            settings.renderer = settings.rendererActive = *change.renderer;
        if (change.crtProfile)
        {
            settings.crtProfile = *change.crtProfile;
            settings.crt = *change.crtProfile != "none";
        }
        if (change.crt)
            settings.crt = *change.crt;
        if (change.blending)
            settings.blending = *change.blending;
        if (change.blendingFrames)
            settings.blendingFrames = *change.blendingFrames;
        if (change.blendingWeights)
            settings.blendingWeights = *change.blendingWeights;
        if (change.view)
            settings.view = *change.view;
        out = settings;
        return true;
    }
};

/// Registers a provider for one test, and always takes it away again: the registry is process-wide
struct ScopedDisplay
{
    explicit ScopedDisplay(std::shared_ptr<IWindowViewProvider> provider) { WindowView::SetProvider(std::move(provider)); }
    ~ScopedDisplay() { WindowView::SetProvider(nullptr); }
};
}  // namespace

TEST(WindowDisplay_Test, HeadlessThereIsNoWindow)
{
    WindowView::SetProvider(nullptr);
    const WindowDisplay::Result get = WindowDisplay::Get();
    EXPECT_EQ(get.status, WindowDisplay::Status::NoWindow);
    EXPECT_STREQ(WindowDisplay::StatusName(get.status), "no-window");

    WindowDisplayChange change;
    change.crt = true;
    EXPECT_EQ(WindowDisplay::Set(change).status, WindowDisplay::Status::NoWindow);
}

TEST(WindowDisplay_Test, WordsMakeAChange)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "gpu", "on", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "CRT", "False", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "crt_profile", "CRT-Lottes", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "blending", "1", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "blending_frames", "5", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "blending_weights", "exponential", error));
    EXPECT_EQ(change.gpu, true);
    EXPECT_EQ(change.crt, false);
    EXPECT_EQ(change.crtProfile, "crt-lottes") << "profile words in any case";
    EXPECT_EQ(change.blending, true);
    EXPECT_EQ(change.blendingFrames, 5);
    EXPECT_EQ(change.blendingWeights, "exponential");

    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "gpu", "maybe", error));
    EXPECT_NE(error.find("on or off"), std::string::npos) << error;
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "blending_frames", "6", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "blending_frames", "3x", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "blending_weights", "linear", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "shader", "x", error));
    EXPECT_NE(error.find(WindowDisplay::kKeys), std::string::npos) << "an unknown key lists the keys: " << error;
}

TEST(WindowDisplay_Test, ViewWordsAndTheReport)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "view", "Content", error)) << error;
    EXPECT_EQ(change.view, "content") << "any case in, the canonical word out";
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "view", "screen", error));
    EXPECT_EQ(change.view, "screen");
    EXPECT_FALSE(change.Empty());

    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "view", "paper", error));
    EXPECT_NE(error.find("full, screen, content"), std::string::npos) << "a bad word lists the views: " << error;
    EXPECT_EQ(change.view, "screen") << "a refused word changes nothing";
    EXPECT_NE(std::string(WindowDisplay::kKeys).find("view"), std::string::npos);

    FakeDisplay fake;
    const StateNode report = WindowDisplay::Report(fake.settings);
    const StateNode* view = report.find("view");
    ASSERT_NE(view, nullptr);
    EXPECT_EQ(view->s, "full") << "the whole frame until asked";
    const StateNode* views = report.find("views");
    ASSERT_NE(views, nullptr);
    ASSERT_EQ(views->items.size(), 3u);
    EXPECT_EQ(views->items[1].s, "screen");
}

TEST(WindowDisplay_Test, ViewIsAppliedThroughTheProvider)
{
    auto fake = std::make_shared<FakeDisplay>();
    ScopedDisplay registered(fake);
    WindowDisplayChange change;
    change.view = "content";
    const WindowDisplay::Result r = WindowDisplay::Set(change);
    ASSERT_TRUE(r.Ok()) << r.error;
    EXPECT_EQ(r.settings.view, "content");
    EXPECT_NE(WindowDisplay::Summary(r.settings).find("view content"), std::string::npos);
}

TEST(WindowDisplay_Test, SetAppliesAndAnswersTheNewSettings)
{
    auto fake = std::make_shared<FakeDisplay>();
    ScopedDisplay registered(fake);

    WindowDisplayChange change;
    change.crtProfile = "crt-lottes";
    change.blending = true;
    change.blendingFrames = 3;
    const WindowDisplay::Result r = WindowDisplay::Set(change);
    ASSERT_TRUE(r.Ok()) << r.error;
    EXPECT_EQ(fake->applied, 1);
    EXPECT_TRUE(r.settings.crt);
    EXPECT_EQ(r.settings.crtProfile, "crt-lottes");
    EXPECT_TRUE(r.settings.blending);
    EXPECT_EQ(r.settings.blendingFrames, 3);

    // An empty change only reads
    const WindowDisplay::Result read = WindowDisplay::Set(WindowDisplayChange());
    ASSERT_TRUE(read.Ok());
    EXPECT_EQ(fake->applied, 1);
}

TEST(WindowDisplay_Test, SetRefusesWhatTheWindowDoesNotOffer)
{
    auto fake = std::make_shared<FakeDisplay>();
    ScopedDisplay registered(fake);

    WindowDisplayChange profile;
    profile.crtProfile = "crt-royale";  // not in this window's list
    const WindowDisplay::Result badProfile = WindowDisplay::Set(profile);
    EXPECT_EQ(badProfile.status, WindowDisplay::Status::BadParameter);
    EXPECT_NE(badProfile.error.find("none, basic, crt-lottes"), std::string::npos) << badProfile.error;

    WindowDisplayChange shader;
    shader.crtProfile = "shader:mine";  // offered, but runs on the GPU only
    const WindowDisplay::Result noGpuShader = WindowDisplay::Set(shader);
    EXPECT_EQ(noGpuShader.status, WindowDisplay::Status::Unavailable);
    EXPECT_NE(noGpuShader.error.find("gpu=on"), std::string::npos) << noGpuShader.error;

    WindowDisplayChange gpu;
    gpu.gpu = true;
    const WindowDisplay::Result noGpu = WindowDisplay::Set(gpu);
    EXPECT_EQ(noGpu.status, WindowDisplay::Status::Unavailable);
    EXPECT_STREQ(WindowDisplay::StatusName(noGpu.status), "unavailable");
    EXPECT_EQ(fake->applied, 0) << "nothing applied after a refusal";

    gpu.gpu = false;  // off is always possible
    EXPECT_TRUE(WindowDisplay::Set(gpu).Ok());
}

TEST(WindowDisplay_Test, ReportAndSummary)
{
    FakeDisplay fake;
    fake.settings.crt = true;
    fake.settings.crtProfile = "basic";
    fake.settings.blendingFrames = 4;

    const StateNode report = WindowDisplay::Report(fake.settings);
    ASSERT_EQ(report.kind, StateNode::Kind::Object);
    std::string keys;
    for (const auto& member : report.members)
        keys += member.first + " ";
    EXPECT_EQ(keys, "backend gpu_available gpu renderer renderers renderer_active crt crt_profile crt_profiles blending blending_frames blending_weights "
                    "blending_decay smooth_motion effects_device present_policy display_rate lip_sync_offset_ms present emulator fullscreen view views scale integer_scale toolbar status_bar hud hud_theme hud_themes hud_notices "
                    "osd_keyboard osd_keyboard_picture osd_keyboard_pictures osd_keyboard_style osd_keyboard_styles next_layers "
                    "next_layers_mode "
                    "next_layers_shown ");

    EXPECT_EQ(WindowDisplay::Summary(fake.settings),
              "gpu off (unavailable), crt basic, blending off (4 frames, equal), smooth motion off, present auto, view full, "
              "scale free, hud off");
    fake.settings.blendingWeights = "exponential";
    fake.settings.blendingDecay = 0.3;
    fake.settings.scale = 2;
    fake.settings.hud = true;
    fake.settings.hudTheme = "retro_zx";
    fake.settings.smoothMotion = "interpolate";
    EXPECT_EQ(WindowDisplay::Summary(fake.settings),
              "gpu off (unavailable), crt basic, blending off (4 frames, exponential 0.3), smooth motion interpolate "
              "(gpu), present auto, view full, scale 2x, hud on (retro_zx)");
    fake.settings.integerScale = false;
    EXPECT_EQ(WindowDisplay::Summary(fake.settings),
              "gpu off (unavailable), crt basic, blending off (4 frames, exponential 0.3), smooth motion interpolate "
              "(gpu), present auto, view full, scale 2x, picture fills the window, hud on (retro_zx)");
    fake.settings.integerScale = true;

    // The presenter's timing and smooth motion's counters
    fake.settings.present.presenter = "metal";
    fake.settings.present.late = 3;
    fake.settings.present.smooth = "interpolate";
    fake.settings.present.heldFlicker = 7;
    fake.settings.present.smoothBehind = 3;
    fake.settings.present.smoothTooSlow = true;
    fake.settings.present.smoothSteppedDown = true;
    fake.settings.present.lite = 19;
    fake.settings.present.smoothStarved = 11;
    fake.settings.present.clock = "audio";
    fake.settings.present.beatFrames = 500;
    fake.settings.present.offBeat = 4;
    fake.settings.present.held = 12;
    fake.settings.present.heldForPool = 5;
    fake.settings.present.gaveWay = 9;
    fake.settings.present.repeated = 21;
    fake.settings.present.soundOffsetP99Ms = 6.5;
    StateNode full = WindowDisplay::Report(fake.settings);
    const StateNode& present = full["present"];
    ASSERT_NE(present.find("smooth"), nullptr);
    EXPECT_EQ(present.find("presenter")->s, "metal");
    EXPECT_EQ(present.find("late")->i, 3);
    EXPECT_EQ(present.find("clock")->s, "audio");
    ASSERT_NE(present.find("low_latency"), nullptr);
    EXPECT_FALSE(present.find("low_latency")->b);
    fake.settings.present.lowLatency = true;
    EXPECT_TRUE(WindowDisplay::Report(fake.settings)["present"].find("low_latency")->b);
    ASSERT_NE(present.find("timed_at"), nullptr);
    EXPECT_EQ(present.find("timed_at")->s, "");
    fake.settings.present.timedAt = "paint";
    EXPECT_EQ(WindowDisplay::Report(fake.settings)["present"].find("timed_at")->s, "paint");
    ASSERT_NE(present.find("beat"), nullptr);
    EXPECT_EQ(present.find("beat")->find("frames")->i, 500);
    EXPECT_EQ(present.find("beat")->find("off")->i, 4);
    ASSERT_NE(present.find("back_pressure"), nullptr);
    EXPECT_EQ(present.find("back_pressure")->find("held")->i, 12);
    EXPECT_EQ(present.find("back_pressure")->find("pool")->i, 5);
    EXPECT_EQ(present.find("back_pressure")->find("gave_way")->i, 9);
    EXPECT_EQ(present.find("repeated")->i, 21);
    ASSERT_NE(present.find("sound_offset_ms"), nullptr);
    EXPECT_DOUBLE_EQ(present.find("sound_offset_ms")->find("p99")->d, 6.5);
    EXPECT_EQ(present.find("smooth")->find("mode")->s, "interpolate");
    EXPECT_EQ(present.find("smooth")->find("held_flicker")->i, 7);
    EXPECT_EQ(present.find("smooth")->find("behind")->i, 3);
    EXPECT_TRUE(present.find("smooth")->find("too_slow")->b);
    EXPECT_TRUE(present.find("smooth")->find("stepped_down")->b);
    EXPECT_EQ(present.find("smooth")->find("lite")->i, 19);
    EXPECT_EQ(present.find("smooth")->find("starved")->i, 11);
    ASSERT_NE(present.find("vrr"), nullptr);
    ASSERT_NE(present.find("display"), nullptr);

    // The present policy shows for a native presenter, the lip sync trim when set
    fake.settings.smoothMotion = "off";
    fake.settings.presentPolicy = "vsync";
    fake.settings.lipSyncOffsetMs = -40;
    EXPECT_EQ(WindowDisplay::Summary(fake.settings),
              "gpu off (unavailable), crt basic, blending off (4 frames, exponential 0.3), smooth motion off, "
              "present vsync (vsync), lip sync -40 ms, view full, scale 2x, hud on (retro_zx)");

    // How the frames are timed: the screen's counters, a delay it cannot hold named in the line
    PresentTimingStats timing;
    timing.delayClamped = true;
    timing.maxDelayNs = 184'320'000;
    timing.clampedFrames = 50;
    timing.early = 2;
    timing.carried = 1;
    timing.cuts = 4;
    timing.carryNs = -1'500'000;
    FillPresentTiming(fake.settings.present, timing);
    const StateNode timed = WindowDisplay::Report(fake.settings)["present"];
    const StateNode* node = timed.find("timing");
    ASSERT_NE(node, nullptr);
    EXPECT_TRUE(node->find("delay_clamped")->b);
    EXPECT_DOUBLE_EQ(node->find("max_delay_ms")->d, 184.32);
    EXPECT_EQ(node->find("clamped_frames")->i, 50);
    EXPECT_EQ(node->find("early")->i, 2);
    EXPECT_EQ(node->find("carried")->i, 1);
    EXPECT_EQ(node->find("cuts")->i, 4);
    EXPECT_DOUBLE_EQ(node->find("carry_ms")->d, -1.5);
    EXPECT_NE(WindowDisplay::Summary(fake.settings)
                  .find("video delay held at 184 ms (the sound comes later: the picture leads it)"),
              std::string::npos)
        << WindowDisplay::Summary(fake.settings);
}

TEST(WindowDisplay_Test, TheWindowsOtherWordsMakeAChange)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "blending_decay", "0.3", error)) << error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "fullscreen", "on", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "scale", "3", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "integer_scale", "off", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "toolbar", "off", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "status_bar", "false", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "hud", "yes", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "hud_theme", "Retro_ZX", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "hud_notice.ram-page", "off", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "osd_keyboard", "1", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "osd_keyboard_picture", "pentagon2plus", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "osd_keyboard_style", "Hybrid", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "next_layers", "on", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "next_layers_mode", "Winner", error));
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "next_layer.sprites", "off", error));
    EXPECT_DOUBLE_EQ(*change.blendingDecay, 0.3);
    EXPECT_EQ(change.fullscreen, true);
    EXPECT_EQ(change.scale, 3);
    EXPECT_EQ(change.integerScale, false);
    EXPECT_EQ(change.toolbar, false);
    EXPECT_EQ(change.statusBar, false);
    EXPECT_EQ(change.hud, true);
    EXPECT_EQ(change.hudTheme, "retro_zx");
    EXPECT_EQ(change.hudNotices.at("ram-page"), false);
    EXPECT_EQ(change.osdKeyboard, true);
    EXPECT_EQ(change.osdKeyboardPicture, "pentagon2plus");
    EXPECT_EQ(change.osdKeyboardStyle, "hybrid");
    EXPECT_EQ(change.nextLayers, true);
    EXPECT_EQ(change.nextLayersMode, "winner");
    EXPECT_EQ(change.nextLayersShown.at("sprites"), false);
    EXPECT_FALSE(change.Empty());

    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "blending_decay", "0.95", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "blending_decay", "0,3", error)) << "a locale's comma is no number";
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "scale", "5", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "scale", "2.5", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "integer_scale", "maybe", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "next_layers_mode", "stacked", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "next_layer.copper", "on", error));
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "hud_notice.ram-page", "maybe", error));
}

TEST(WindowDisplay_Test, RendererWordsOfferAndSummary)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "renderer", "Vulkan", error)) << error;
    EXPECT_EQ(change.renderer, "vulkan");
    EXPECT_FALSE(change.Empty());
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "renderer", "OpenGL", error)) << error;
    EXPECT_EQ(change.renderer, "gl");
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "renderer", "metal", error));
    EXPECT_NE(error.find("gl or vulkan"), std::string::npos) << error;

    // Vulkan only where the window offers it
    auto fake = std::make_shared<FakeDisplay>();
    fake->settings.gpu = true;
    fake->settings.renderers = {"gl"};
    fake->settings.rendererActive = "gl";
    ScopedDisplay scoped(fake);
    WindowDisplayChange vulkan;
    vulkan.renderer = "vulkan";
    const WindowDisplay::Result refused = WindowDisplay::Set(vulkan);
    EXPECT_EQ(refused.status, WindowDisplay::Status::Unavailable);
    EXPECT_NE(refused.error.find("use gl"), std::string::npos) << refused.error;
    EXPECT_EQ(fake->applied, 0);

    fake->settings.renderers = {"gl", "vulkan"};
    const WindowDisplay::Result set = WindowDisplay::Set(vulkan);
    ASSERT_TRUE(set.Ok()) << set.error;
    EXPECT_EQ(set.settings.renderer, "vulkan");
    EXPECT_EQ(fake->applied, 1);
    EXPECT_NE(WindowDisplay::Summary(set.settings).find(", renderer vulkan,"), std::string::npos)
        << WindowDisplay::Summary(set.settings);

    // Fallen back to GL: the summary says what draws
    WindowDisplaySettings fallen = set.settings;
    fallen.rendererActive = "gl";
    EXPECT_NE(WindowDisplay::Summary(fallen).find(", renderer vulkan (gl draws),"), std::string::npos)
        << WindowDisplay::Summary(fallen);
    const StateNode report = WindowDisplay::Report(fallen);
    const StateNode* active = report.find("renderer_active");
    ASSERT_NE(active, nullptr);
    EXPECT_EQ(active->s, "gl");
}

TEST(WindowDisplay_Test, SmoothMotionWords)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "smooth_motion", "Interpolate", error)) << error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "effects_device", "CPU", error)) << error;
    EXPECT_EQ(change.smoothMotion, "interpolate");
    EXPECT_EQ(change.effectsDevice, "cpu");
    EXPECT_FALSE(change.Empty());
    WindowDisplayChange lite;
    EXPECT_TRUE(WindowDisplay::ApplyWord(lite, "smooth_motion", "Interpolate-Lite", error)) << error;
    EXPECT_EQ(lite.smoothMotion, "interpolate-lite");
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "smooth_motion", "motion", error));
    EXPECT_NE(error.find("off, blend, interpolate, interpolate-lite or auto"), std::string::npos) << error;
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "effects_device", "npu", error));
    // View > Video Synchronization's mode
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "smooth_motion", "AUTO", error)) << error;
    EXPECT_EQ(change.smoothMotion, "auto");
}

TEST(WindowDisplay_Test, VideoSyncStepInTheReportAndSummary)
{
    WindowDisplaySettings s;
    s.smoothMotion = "auto";
    s.present.sync = "interpolate";
    s.present.syncReason = "no VRR: the display has a fixed refresh";
    StateNode report = WindowDisplay::Report(s);
    const StateNode* sync = report["present"].find("sync");
    ASSERT_NE(sync, nullptr);
    EXPECT_EQ(sync->find("mode")->s, "interpolate");
    EXPECT_EQ(sync->find("reason")->s, "no VRR: the display has a fixed refresh");
    EXPECT_NE(WindowDisplay::Summary(s).find("video sync interpolate (no VRR: the display has a fixed refresh)"),
              std::string::npos)
        << WindowDisplay::Summary(s);
    s.present.sync = "off";
    EXPECT_EQ(WindowDisplay::Summary(s).find("video sync"), std::string::npos);
}

TEST(WindowDisplay_Test, PresentPolicyAndLipSyncWords)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(change.Empty());
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "present_policy", "VRR", error)) << error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "lip_sync_offset_ms", "-200", error)) << error;
    EXPECT_EQ(change.presentPolicy, "vrr");
    EXPECT_EQ(change.lipSyncOffsetMs, -200);
    EXPECT_FALSE(change.Empty());
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "present_policy", "gsync", error));
    EXPECT_NE(error.find("auto, vrr or vsync"), std::string::npos) << error;
    for (const char* bad : {"201", "-201", "2.5", "x", ""})
        EXPECT_FALSE(WindowDisplay::ApplyWord(change, "lip_sync_offset_ms", bad, error)) << bad;
    EXPECT_EQ(change.lipSyncOffsetMs, -200) << "a refused word keeps the last value";
}

TEST(WindowDisplay_Test, NumbersInWordsIgnoreTheLocale)
{
    double value = 0;
    EXPECT_TRUE(WindowDisplay::ParseNumber("0.3", value));
    EXPECT_DOUBLE_EQ(value, 0.3);
    EXPECT_TRUE(WindowDisplay::ParseNumber("-2", value));
    EXPECT_DOUBLE_EQ(value, -2.0);
    EXPECT_TRUE(WindowDisplay::ParseNumber(".5", value));
    EXPECT_DOUBLE_EQ(value, 0.5);
    for (const char* bad : {"", "-", ".", "1e3", "0,5", "1.2.3", "x"})
        EXPECT_FALSE(WindowDisplay::ParseNumber(bad, value)) << bad;
    EXPECT_EQ(WindowDisplay::NumberWord(0.3), "0.3");
    EXPECT_EQ(WindowDisplay::NumberWord(2.0), "2");
    EXPECT_EQ(WindowDisplay::NumberWord(-1.25), "-1.25");
    EXPECT_EQ(WindowDisplay::NumberWord(0.30000001192092896), "0.3") << "a float's tail is not shown";
}

TEST(WindowDisplay_Test, SetRefusesAThemeANoticeOrAPictureTheWindowDoesNotOffer)
{
    auto fake = std::make_shared<FakeDisplay>();
    fake->settings.hudThemes = {"dark_glass", "retro_zx"};
    fake->settings.hudNotices = {{"ram-page", true}};
    ScopedDisplay registered(fake);

    WindowDisplayChange theme;
    theme.hudTheme = "neon";
    const WindowDisplay::Result badTheme = WindowDisplay::Set(theme);
    EXPECT_EQ(badTheme.status, WindowDisplay::Status::BadParameter);
    EXPECT_NE(badTheme.error.find("dark_glass, retro_zx"), std::string::npos) << badTheme.error;

    WindowDisplayChange notice;
    notice.hudNotices["no-such"] = true;
    EXPECT_EQ(WindowDisplay::Set(notice).status, WindowDisplay::Status::BadParameter);

    WindowDisplayChange picture;
    picture.osdKeyboardPicture = "zx48k";
    EXPECT_EQ(WindowDisplay::Set(picture).status, WindowDisplay::Status::Unavailable) << "no pictures for this machine";
    fake->settings.osdKeyboardPictures = {"pentagon"};
    EXPECT_EQ(WindowDisplay::Set(picture).status, WindowDisplay::Status::BadParameter);
    EXPECT_EQ(fake->applied, 0);
}

TEST(WindowDisplay_Test, CrtParametersHeadlessWordsAndValidation)
{
    WindowView::SetProvider(nullptr);
    EXPECT_EQ(WindowDisplay::GetCrtParameters().status, WindowDisplay::Status::NoWindow);

    CrtParameterChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyCrtParameterWord(change, "curvature=0.1", error)) << error;
    EXPECT_TRUE(WindowDisplay::ApplyCrtParameterWord(change, "gamma+=2", error));
    EXPECT_TRUE(WindowDisplay::ApplyCrtParameterWord(change, "gamma-=0.5", error));
    EXPECT_TRUE(WindowDisplay::ApplyCrtParameterWord(change, "reset=bloom_radius", error));
    EXPECT_TRUE(WindowDisplay::ApplyCrtParameterWord(change, "reset", error));
    ASSERT_EQ(change.values.size(), 1u);
    EXPECT_DOUBLE_EQ(change.values[0].second, 0.1);
    ASSERT_EQ(change.steps.size(), 2u);
    EXPECT_DOUBLE_EQ(change.steps[0].second, 2.0);
    EXPECT_DOUBLE_EQ(change.steps[1].second, -0.5);
    EXPECT_EQ(change.reset, std::vector<std::string>{"bloom_radius"});
    EXPECT_TRUE(change.resetAll);
    EXPECT_FALSE(WindowDisplay::ApplyCrtParameterWord(change, "curvature", error));
    EXPECT_FALSE(WindowDisplay::ApplyCrtParameterWord(change, "curvature=high", error));

    // A window without the parameters' verbs (the default of the interface) answers so
    auto fake = std::make_shared<FakeDisplay>();
    ScopedDisplay registered(fake);
    const WindowDisplay::ParametersResult none = WindowDisplay::GetCrtParameters();
    EXPECT_EQ(none.status, WindowDisplay::Status::NoWindow);
    EXPECT_NE(none.error.find("no CRT parameters"), std::string::npos) << none.error;
}

TEST(WindowDisplay_Test, ThePublishedCopyEndsWithTheWindow)
{
    auto fake = std::make_shared<FakeDisplay>();
    WindowView::SetProvider(fake);
    WindowDisplaySettings published = fake->settings;
    published.hud = true;
    WindowView::Publish(published, CrtParameters());
    ASSERT_TRUE(WindowView::PublishedSettings());
    EXPECT_TRUE(WindowView::PublishedSettings()->hud);
    ASSERT_TRUE(WindowView::PublishedCrtParameters());
    WindowView::SetProvider(nullptr);
    EXPECT_FALSE(WindowView::PublishedSettings()) << "no window: nothing published stays";
    EXPECT_FALSE(WindowView::PublishedCrtParameters());
}

TEST(WindowDisplay_Test, DisplayRateWordsAndSummary)
{
    WindowDisplayChange change;
    std::string error;
    EXPECT_TRUE(WindowDisplay::ApplyWord(change, "display_rate", "Match", error)) << error;
    EXPECT_EQ(change.displayRate, "match");
    EXPECT_FALSE(change.Empty());
    EXPECT_FALSE(WindowDisplay::ApplyWord(change, "display_rate", "50", error));
    EXPECT_NE(error.find("keep or match"), std::string::npos) << error;

    WindowDisplaySettings s;
    s.displayRate = "match";
    s.present.displayState = "matched";
    s.present.displayHz = 50;
    s.present.machineHz = 48.83;
    s.present.originalHz = 60;
    EXPECT_NE(WindowDisplay::Summary(s).find("display rate match (50 Hz for 48.83, was 60)"), std::string::npos)
        << WindowDisplay::Summary(s);
    s.present.displayState = "unchanged";
    s.present.displayReason = "no mode within 5 % of 48.83 Hz";
    EXPECT_NE(WindowDisplay::Summary(s).find("display rate match (no mode within 5 % of 48.83 Hz)"), std::string::npos)
        << WindowDisplay::Summary(s);
    s.displayRate = "keep";
    EXPECT_EQ(WindowDisplay::Summary(s).find("display rate"), std::string::npos);
}
