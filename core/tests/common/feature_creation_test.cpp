#include "pch.h"

#include <filesystem>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "base/featuremanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/sound/soundmanager.h"

/// Feature state at instance creation, and where it is kept:
/// - [SOUND] Enabled = 0 (the INI or a create override) starts the instance with the feature `sound` off, and the
///   sound manager's cache follows it before the first frame;
/// - a switch is the instance's own state: no features.ini appears in the working folder (it is written only by an
///   explicit save)

namespace fs = std::filesystem;

TEST(FeatureCreation_Test, SoundEnabledZeroStartsTheInstanceWithoutSound)
{
    Emulator* quiet = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError, RamPowerOn::Zero,
                                                                 [](CONFIG& config) { config.sound.enabled = 0; });
    ASSERT_NE(quiet, nullptr);
    EXPECT_FALSE(quiet->GetFeatureManager()->isEnabled(Features::kSoundGeneration));
    ASSERT_NE(quiet->GetContext()->pSoundManager, nullptr);
    quiet->RunNFrames(1);
    EXPECT_TRUE(quiet->GetContext()->pSoundManager->isGenerationOff()) << "the cache follows the feature at once";
    // Still a runtime switch: on again, the next frame synthesizes
    ASSERT_TRUE(quiet->GetFeatureManager()->setFeature(Features::kSoundGeneration, true));
    quiet->RunNFrames(1);
    EXPECT_FALSE(quiet->GetContext()->pSoundManager->isGenerationOff());
    EmulatorTestHelper::CleanupEmulator(quiet);

    // The shipped INI says Enabled=1: the default stays on
    Emulator* loud = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError, RamPowerOn::Zero);
    ASSERT_NE(loud, nullptr);
    EXPECT_EQ(loud->GetContext()->config.sound.enabled, 1);
    EXPECT_TRUE(loud->GetFeatureManager()->isEnabled(Features::kSoundGeneration));
    EmulatorTestHelper::CleanupEmulator(loud);
}

TEST(FeatureCreation_Test, ASwitchWritesNoFeaturesIni)
{
    const fs::path ini = fs::current_path() / kFeaturesIni;
    std::error_code ec;
    const bool existed = fs::exists(ini, ec);
    const fs::file_time_type before = existed ? fs::last_write_time(ini, ec) : fs::file_time_type{};

    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError, RamPowerOn::Zero);
    ASSERT_NE(emulator, nullptr);
    FeatureManager* features = emulator->GetFeatureManager();
    ASSERT_TRUE(features->setFeature(Features::kSoundGeneration, false));
    ASSERT_TRUE(features->setFeature(Features::kSoundGeneration, true));
    EmulatorTestHelper::CleanupEmulator(emulator);

    EXPECT_EQ(fs::exists(ini, ec), existed) << "a switch created " << ini.string();
    // The ticks, not the time points: googletest prints a file_time_type through std::format's floating-point
    // to_chars, which the macOS 12 deployment target does not have (the build fails)
    if (existed)
    {
        EXPECT_EQ(fs::last_write_time(ini, ec).time_since_epoch().count(), before.time_since_epoch().count())
            << "a switch rewrote " << ini.string();
    }
}
