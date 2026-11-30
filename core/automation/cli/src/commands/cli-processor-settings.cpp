// CLI Settings and Feature Commands
// Extracted from cli-processor.cpp - 2026-01-08

#include <base/featuremanager.h>
#include <emulator/emulator.h>
#include <emulator/emulatormanager.h>
#include <emulator/platform.h>
#include <emulator/sound/audio.h>
#include <emulator/sound/soundcharactersettings.h>
#include <emulator/sound/soundmanager.h>

#include <iostream>
#include <sstream>
#include <thread>

#include "emulator/readoutschanged.h"
#include "cli-processor.h"

namespace
{
/// Sound-character rows of the settings listing (ay_voicing, ay_punch,
/// ay_room, beeper_punch) - one source for every automation surface
void AppendSoundCharacterSettings(std::stringstream& ss, EmulatorContext* context)
{
    if (!context->pSoundManager)
        return;
    for (const SoundCharacterSettings::Descriptor& d : SoundCharacterSettings::Descriptors())
    {
        std::string label = std::string("  ") + d.name;
        label.resize(16, ' ');
        ss << label << "= " << SoundCharacterSettings::Get(*context->pSoundManager, d.name) << "  (" << d.description
           << ")" << CLIProcessor::NEWLINE;
    }
}
}  // namespace

// HandleSetting - lines 3137-3388
void CLIProcessor::HandleSetting(const ClientSession& session, const std::vector<std::string>& args)
{
    // Get the selected emulator
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("Error: No emulator selected.") + NEWLINE);
        return;
    }

    // Get emulator context
    EmulatorContext* context = emulator->GetContext();
    if (!context)
    {
        session.SendResponse(std::string("Error: Unable to access emulator context.") + NEWLINE);
        return;
    }

    CONFIG& config = context->config;

    // fast_tape is backed by the runtime 'fasttape' feature (the sole control
    // plane of the fast-load mechanism) — same switch as 'feature fasttape on|off'
    FeatureManager* featureManager = context->pFeatureManager;

    // The live host speed setting; config.speed_multiplier is only the ini startup value
    const int hostSpeed = context->pCore ? context->pCore->GetHostSpeedMultiplier() : config.speed_multiplier;
    // Host speed x the machine's own hardware turbo (TS-Conf 7/14 MHz...): the CPU clock the guest sees
    const int effectiveSpeed = context->pCore ? context->pCore->GetSpeedMultiplier() : hostSpeed;

    // If no arguments, show all settings (list)
    if (args.empty())
    {
        std::stringstream ss;
        ss << "Current Settings:" << NEWLINE;
        ss << "==================" << NEWLINE;
        ss << NEWLINE;

        ss << "I/O Acceleration:" << NEWLINE;
        ss << "  fast_tape     = " << (featureManager && featureManager->isEnabled(Features::kFastTape) ? "on" : "off") << "  (Fast tape loading)" << NEWLINE;
        ss << "  turbo_tape    = " << (featureManager && featureManager->isEnabled(Features::kTurboTape) ? "on" : "off") << "  (Turbo tape loading)" << NEWLINE;
        ss << "  fast_disk     = " << (config.wd93_nodelay ? "on" : "off") << "  (Fast disk I/O - no WD1793 delays)"
           << NEWLINE;
        ss << NEWLINE;

        ss << "Disk Interface:" << NEWLINE;
        ss << "  trdos_present = " << (config.trdos_present ? "on" : "off") << "  (TR-DOS Beta Disk interface)"
           << NEWLINE;
        ss << "  trdos_traps   = " << (config.trdos_traps ? "on" : "off") << "  (TR-DOS traps)" << NEWLINE;
        ss << NEWLINE;

        ss << "Performance & Speed:" << NEWLINE;
        ss << "  speed         = ";
        if (config.turbo_mode)
            ss << "unlimited";
        else
            ss << hostSpeed << "x";
        ss << "  (CPU speed multiplier: 1, 2, 4, 8, 16, unlimited)" << NEWLINE;
        ss << "  effective     = " << effectiveSpeed
           << "x  (read-only: host speed x the machine's hardware turbo)" << NEWLINE;
        ss << "  turbo_audio   = " << (config.turbo_mode_audio ? "on" : "off") << "  (Enable audio in turbo mode)"
           << NEWLINE;
        ss << NEWLINE;

        ss << "Audio:" << NEWLINE;
        ss << "  audio_rate    = ";
        if (context->pSoundManager)
        {
            const uint32_t pin = context->pSoundManager->getCoreRatePin();
            if (pin)
                ss << pin;
            else
                ss << "auto";
            ss << "  (currently " << context->pSoundManager->getCoreRate() << " Hz)";
        }
        else
        {
            ss << "unavailable";
        }
        ss << "  (Core audio rate: 44100..192000 or auto = follow device/config)" << NEWLINE;
        AppendSoundCharacterSettings(ss, context);
        ss << NEWLINE;

        ss << "Use: setting <name> <value>  to change a setting" << NEWLINE;
        ss << "Example: setting fast_tape on" << NEWLINE;

        session.SendResponse(ss.str());
        return;
    }

    // Get setting name
    std::string settingName = args[0];
    std::transform(settingName.begin(), settingName.end(), settingName.begin(), ::tolower);

    // Handle special commands
    if (settingName == "list")
    {
        // Redirect to show all settings (same as no arguments)
        std::stringstream ss;
        ss << "Current Settings:" << NEWLINE;
        ss << "==================" << NEWLINE;
        ss << NEWLINE;

        ss << "I/O Acceleration:" << NEWLINE;
        ss << "  fast_tape     = " << (featureManager && featureManager->isEnabled(Features::kFastTape) ? "on" : "off") << "  (Fast tape loading)" << NEWLINE;
        ss << "  turbo_tape    = " << (featureManager && featureManager->isEnabled(Features::kTurboTape) ? "on" : "off") << "  (Turbo tape loading)" << NEWLINE;
        ss << "  fast_disk     = " << (config.wd93_nodelay ? "on" : "off") << "  (Fast disk I/O - no WD1793 delays)"
           << NEWLINE;
        ss << NEWLINE;

        ss << "Disk Interface:" << NEWLINE;
        ss << "  trdos_present = " << (config.trdos_present ? "on" : "off") << "  (TR-DOS Beta Disk interface)"
           << NEWLINE;
        ss << "  trdos_traps   = " << (config.trdos_traps ? "on" : "off") << "  (TR-DOS traps)" << NEWLINE;
        ss << NEWLINE;

        ss << "Performance & Speed:" << NEWLINE;
        ss << "  speed         = ";
        if (config.turbo_mode)
            ss << "unlimited";
        else
            ss << hostSpeed << "x";
        ss << "  (CPU speed multiplier: 1, 2, 4, 8, 16, unlimited)" << NEWLINE;
        ss << "  effective     = " << effectiveSpeed
           << "x  (read-only: host speed x the machine's hardware turbo)" << NEWLINE;
        ss << "  turbo_audio   = " << (config.turbo_mode_audio ? "on" : "off") << "  (Enable audio in turbo mode)"
           << NEWLINE;
        ss << NEWLINE;

        ss << "Audio:" << NEWLINE;
        ss << "  audio_rate    = ";
        if (context->pSoundManager)
        {
            const uint32_t pin = context->pSoundManager->getCoreRatePin();
            if (pin)
                ss << pin;
            else
                ss << "auto";
            ss << "  (currently " << context->pSoundManager->getCoreRate() << " Hz)";
        }
        else
        {
            ss << "unavailable";
        }
        ss << "  (Core audio rate: 44100..192000 or auto = follow device/config)" << NEWLINE;
        AppendSoundCharacterSettings(ss, context);
        ss << NEWLINE;

        ss << "Use: setting <name> <value>  to change a setting" << NEWLINE;
        ss << "Example: setting fast_tape on" << NEWLINE;

        session.SendResponse(ss.str());
        return;
    }

    // If only setting name provided, show current value
    if (args.size() == 1)
    {
        std::stringstream ss;

        if (settingName == "fast_tape")
        {
            ss << "fast_tape = " << (featureManager && featureManager->isEnabled(Features::kFastTape) ? "on" : "off") << NEWLINE;
            ss << "Description: Fast tape loading (bypasses audio emulation)" << NEWLINE;
        }
        else if (settingName == "turbo_tape")
        {
            ss << "turbo_tape = " << (featureManager && featureManager->isEnabled(Features::kTurboTape) ? "on" : "off") << NEWLINE;
            ss << "Description: Turbo tape loading (warp speed while a tape signal plays, custom loaders included)" << NEWLINE;
        }
        else if (settingName == "fast_disk")
        {
            ss << "fast_disk = " << (config.wd93_nodelay ? "on" : "off") << NEWLINE;
            ss << "Description: Fast disk I/O (removes WD1793 controller delays)" << NEWLINE;
        }
        else if (settingName == "trdos_present")
        {
            ss << "trdos_present = " << (config.trdos_present ? "on" : "off") << NEWLINE;
            ss << "Description: Enable Beta128 TR-DOS disk interface" << NEWLINE;
        }
        else if (settingName == "trdos_traps")
        {
            ss << "trdos_traps = " << (config.trdos_traps ? "on" : "off") << NEWLINE;
            ss << "Description: Use TR-DOS traps for faster disk operations" << NEWLINE;
        }
        else if (settingName == "speed" || settingName == "max_cpu_speed")
        {
            ss << "speed = ";
            if (config.turbo_mode)
                ss << "unlimited" << NEWLINE;
            else
                ss << hostSpeed << "x" << NEWLINE;
            ss << "Description: Maximum CPU speed multiplier (1, 2, 4, 8, 16, unlimited)" << NEWLINE;
        }
        else if (settingName == "effective_speed" || settingName == "effective")
        {
            ss << "effective_speed = " << effectiveSpeed << "x" << NEWLINE;
            ss << "Description: Read-only. Host speed x the machine's hardware turbo (the CPU clock multiplier in effect)"
               << NEWLINE;
        }
        else if (settingName == "turbo_audio")
        {
            ss << "turbo_audio = " << (config.turbo_mode_audio ? "on" : "off") << NEWLINE;
            ss << "Description: Enable audio generation in turbo mode (high pitch)" << NEWLINE;
        }
        else if (settingName == "audio_rate")
        {
            if (context->pSoundManager)
            {
                const uint32_t pin = context->pSoundManager->getCoreRatePin();
                ss << "audio_rate = " << (pin ? std::to_string(pin) : "auto")
                   << "  (currently " << context->pSoundManager->getCoreRate() << " Hz)" << NEWLINE;
            }
            else
            {
                ss << "audio_rate = unavailable (sound manager not initialized)" << NEWLINE;
            }
            ss << "Description: Core audio rate pin (44100, 48000, 88200, 96000, 176400, 192000 or auto)" << NEWLINE;
            ss << "Runtime only - not saved to the ini. auto follows the priority chain:" << NEWLINE;
            ss << "device rate > [SOUND] CoreRate > 44100" << NEWLINE;
        }
        else if (const SoundCharacterSettings::Descriptor* d = SoundCharacterSettings::Find(settingName))
        {
            if (context->pSoundManager)
            {
                ss << d->name << " = " << SoundCharacterSettings::Get(*context->pSoundManager, d->name) << NEWLINE;
                std::string allowed;
                for (const std::string& v : SoundCharacterSettings::AllowedValues(d->name))
                    allowed += (allowed.empty() ? "" : ", ") + v;
                ss << "Values: " << allowed << NEWLINE;
            }
            else
            {
                ss << d->name << " = unavailable (sound manager not initialized)" << NEWLINE;
            }
            ss << "Description: " << d->description << NEWLINE;
            ss << "Applied at the next frame boundary; runtime only - not saved to the ini" << NEWLINE;
        }
        else
        {
            ss << "Error: Unknown setting '" << settingName << "'" << NEWLINE;
            ss << "Use 'setting' to see all available settings" << NEWLINE;
        }

        session.SendResponse(ss.str());
        return;
    }

    // Setting name and value provided - change the setting
    std::string value = args[1];
    std::string valueLower = value;
    std::transform(valueLower.begin(), valueLower.end(), valueLower.begin(), ::tolower);

    // Apply the setting
    std::stringstream ss;

    // Handle non-boolean settings first
    if (settingName == "effective_speed" || settingName == "effective")
    {
        ss << "Error: effective_speed is read-only (host speed x the machine's hardware turbo; set the host part "
              "with 'setting speed')" << NEWLINE;
    }
    else if (settingName == "speed" || settingName == "max_cpu_speed")
    {
        if (valueLower == "unlimited" || valueLower == "max")
        {
            // Routed through FeatureManager (not Emulator::EnableTurboMode directly) so
            // the TTD-recording lock applies: setFeature() refuses to enable turbo mode
            // while a recording is in progress.
            if (featureManager && featureManager->setFeature(Features::kTurboMode, true))
            {
                ss << "Setting changed: speed = unlimited (Turbo Mode)" << NEWLINE;
            }
            else
            {
                ss << "Error: " << (featureManager ? featureManager->refusalReason(Features::kTurboMode, true)
                                                   : std::string("FeatureManager not available")) << NEWLINE;
            }
        }
        else
        {
            try
            {
                int m = std::stoi(valueLower);
                if (m == 1 || m == 2 || m == 4 || m == 8 || m == 16)
                {
                    if (featureManager)
                        featureManager->setFeature(Features::kTurboMode, false);
                    else
                        emulator->DisableTurboMode();
                    if (emulator->SetSpeedMultiplier(static_cast<uint8_t>(m)))
                        ss << "Setting changed: speed = " << m << "x" << NEWLINE;
                    else
                    {
                        const std::string why = emulator->SpeedLockReason();
                        ss << "Error: Cannot set speed " << m << "x: "
                           << (why.empty() ? std::string("TTD recording is active (only 1x)") : why) << NEWLINE;
                    }
                }
                else
                {
                    ss << "Error: Invalid speed multiplier " << m << ". Use 1, 2, 4, 8, 16, or unlimited" << NEWLINE;
                }
            }
            catch (...)
            {
                ss << "Error: Invalid value '" << value << "'. Use 1, 2, 4, 8, 16, or unlimited" << NEWLINE;
            }
        }
        session.SendResponse(ss.str());
        return;
    }

    if (settingName == "audio_rate")
    {
        SoundManager* soundManager = context->pSoundManager;
        if (!soundManager)
        {
            session.SendResponse(std::string("Error: Sound manager not available for this emulator") + NEWLINE);
            return;
        }

        if (valueLower == "auto" || valueLower == "device" || valueLower == "default")
        {
            soundManager->setCoreRatePin(0);
            ss << "Setting changed: audio_rate = auto (pin released, currently " << soundManager->getCoreRate()
               << " Hz)" << NEWLINE;
        }
        else
        {
            try
            {
                const unsigned long rate = std::stoul(value);
                if (IsSupportedCoreRate(static_cast<uint32_t>(rate)))
                {
                    soundManager->setCoreRatePin(static_cast<uint32_t>(rate));
                    ss << "Setting changed: audio_rate = " << rate << NEWLINE;
                    ss << "Applied at the next frame boundary; deferred while a recording is in progress" << NEWLINE;
                }
                else
                {
                    ss << "Error: Unsupported rate " << value
                       << ". Use 44100, 48000, 88200, 96000, 176400, 192000 or auto" << NEWLINE;
                }
            }
            catch (...)
            {
                ss << "Error: Invalid value '" << value
                   << "'. Use 44100, 48000, 88200, 96000, 176400, 192000 or auto" << NEWLINE;
            }
        }
        session.SendResponse(ss.str());
        return;
    }

    if (SoundCharacterSettings::Find(settingName))
    {
        SoundManager* soundManager = context->pSoundManager;
        if (!soundManager)
        {
            session.SendResponse(std::string("Error: Sound manager not available for this emulator") + NEWLINE);
            return;
        }
        std::string error;
        if (SoundCharacterSettings::Set(*soundManager, settingName, value, error))
        {
            ss << "Setting changed: " << settingName << " = " << SoundCharacterSettings::Get(*soundManager, settingName)
               << " (applied at the next frame boundary)" << NEWLINE;
        }
        else
        {
            ss << "Error: " << error << NEWLINE;
        }
        session.SendResponse(ss.str());
        return;
    }

    // Parse boolean value for remaining settings
    bool boolValue = false;
    if (valueLower == "on" || valueLower == "1" || valueLower == "true" || valueLower == "yes")
    {
        boolValue = true;
    }
    else if (valueLower == "off" || valueLower == "0" || valueLower == "false" || valueLower == "no")
    {
        boolValue = false;
    }
    else
    {
        session.SendResponse(std::string("Error: Invalid value '") + value +
                             "'. Use: on/off, true/false, 1/0, or yes/no" + NEWLINE);
        return;
    }

    if (settingName == "fast_tape")
    {
        if (featureManager && featureManager->setFeature(Features::kFastTape, boolValue))
        {
            ss << "Setting changed: fast_tape = " << (boolValue ? "on" : "off") << NEWLINE;
            ss << "Fast tape loading is now " << (boolValue ? "enabled" : "disabled") << NEWLINE;
        }
        else
        {
            ss << "Error: " << (featureManager ? featureManager->refusalReason(Features::kFastTape, boolValue)
                                               : std::string("FeatureManager not available")) << NEWLINE;
        }
    }
    else if (settingName == "turbo_tape")
    {
        if (featureManager && featureManager->setFeature(Features::kTurboTape, boolValue))
        {
            ss << "Setting changed: turbo_tape = " << (boolValue ? "on" : "off") << NEWLINE;
            ss << "Turbo tape loading is now " << (boolValue ? "enabled" : "disabled") << NEWLINE;
        }
        else
        {
            ss << "Error: " << (featureManager ? featureManager->refusalReason(Features::kTurboTape, boolValue)
                                               : std::string("FeatureManager not available")) << NEWLINE;
        }
    }
    else if (settingName == "fast_disk")
    {
        if (featureManager && featureManager->setFeature(Features::kFastDisk, boolValue))
        {
            config.wd93_nodelay = boolValue;
            ss << "Setting changed: fast_disk = " << (boolValue ? "on" : "off") << NEWLINE;
            ss << "Fast disk loading is now " << (boolValue ? "enabled" : "disabled") << NEWLINE;
        }
        else
        {
            ss << "Error: " << (featureManager ? featureManager->refusalReason(Features::kFastDisk, boolValue)
                                               : std::string("FeatureManager not available")) << NEWLINE;
        }
    }
    else if (settingName == "trdos_present")
    {
        config.trdos_present = boolValue;
        ss << "Setting changed: trdos_present = " << (boolValue ? "on" : "off") << NEWLINE;
        ss << "TR-DOS interface is now " << (boolValue ? "enabled" : "disabled") << NEWLINE;
        ss << "Note: Restart emulator for this change to take effect" << NEWLINE;
    }
    else if (settingName == "trdos_traps")
    {
        config.trdos_traps = boolValue;
        ss << "Setting changed: trdos_traps = " << (boolValue ? "on" : "off") << NEWLINE;
        ss << "TR-DOS traps are now " << (boolValue ? "enabled" : "disabled") << NEWLINE;
    }
    else if (settingName == "turbo_audio")
    {
        config.turbo_mode_audio = boolValue;
        if (config.turbo_mode)
        {
            // Re-enable turbo with/without audio to apply immediately
            emulator->EnableTurboMode(boolValue);
        }
        ss << "Setting changed: turbo_audio = " << (boolValue ? "on" : "off") << NEWLINE;
        ss << "Audio in turbo mode is now " << (boolValue ? "enabled" : "disabled") << NEWLINE;
    }
    else
    {
        ss << "Error: Unknown setting '" << settingName << "'" << NEWLINE;
        ss << "Use 'setting' to see all available settings" << NEWLINE;
    }

    NotifyReadoutsChanged(emulator->GetId(), "settings");  // the set.* toggles a deck shows
    session.SendResponse(ss.str());
}

// HandleFeature - lines 2729-2873
void CLIProcessor::HandleFeature(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected. Use 'select <id>' or 'status' to see available emulators.");
        return;
    }
    auto* featureManager = emulator->GetFeatureManager();
    if (!featureManager)
    {
        session.SendResponse("FeatureManager not available for this emulator.");
        return;
    }

    std::ostringstream out;

    if (!args.empty() && args[0] == "save")
    {
        featureManager->saveToFile("features.ini");
        out << "Feature settings saved to features.ini." << NEWLINE;
        session.SendResponse(out.str());
        return;
    }

    // Feature command logic (moved from FeatureManager)
    if (args.empty() || (args.size() == 1 && args[0].empty()))
    {
        // Print all features in a table
        const int name_width = 15;
        const int state_width = 7;
        const std::string separator =
            "--------------------------------------------------------------------------------";

        out << separator << NEWLINE;
        out << "| " << std::left << std::setw(name_width) << "Name"
            << "| " << std::left << std::setw(state_width) << "State"
            << "| " << std::left << "Description" << NEWLINE;
        out << separator << NEWLINE;

        for (const auto& f : featureManager->listFeatures())
        {
            std::string state_str = f.enabled ? Features::kStateOn : Features::kStateOff;

            out << "| " << std::left << std::setw(name_width) << f.id << "| " << std::left << std::setw(state_width)
                << state_str << "| " << std::left << f.description << NEWLINE;
        }
        out << separator << NEWLINE;

        session.SendResponse(out.str());
        return;
    }
    else if (args.size() == 2)
    {
        const std::string& featureName = args[0];
        const std::string& action = args[1];

        // Note: For shared memory toggle, Memory::UpdateFeatureCache handles pause/resume internally
        if (action == Features::kStateOn)
        {
            if (featureManager->setFeature(featureName, true))
            {
                out << "Feature '" << featureName << "' enabled." << NEWLINE;
                const std::string detail = featureManager->detail(featureName).text;
                if (!detail.empty())
                    out << detail << NEWLINE;
                session.SendResponse(out.str());
                return;
            }
            else if (featureManager->hasFeature(featureName))
            {
                out << "Error: " << featureManager->refusalReason(featureName, true) << NEWLINE;
                session.SendResponse(out.str());
                return;
            }
            else
            {
                out << "Error: Unknown feature '" << featureName << "'." << NEWLINE;
                out << "Available features:" << NEWLINE;
                for (const auto& f : featureManager->listFeatures())
                {
                    out << "  " << f.id;
                    if (!f.alias.empty())
                    {
                        out << " (alias: " << f.alias << ")";
                    }
                    out << NEWLINE;
                }
            }
        }
        else if (action == Features::kStateOff)
        {
            if (featureManager->setFeature(featureName, false))
            {
                out << "Feature '" << featureName << "' disabled." << NEWLINE;
                const std::string detail = featureManager->detail(featureName).text;
                if (!detail.empty())
                    out << detail << NEWLINE;
                session.SendResponse(out.str());
                return;
            }
            else if (featureManager->hasFeature(featureName))
            {
                out << "Error: " << featureManager->refusalReason(featureName, false) << NEWLINE;
                session.SendResponse(out.str());
                return;
            }
            else
            {
                out << "Error: Unknown feature '" << featureName << "'." << NEWLINE;
                out << "Available features:" << NEWLINE;
                for (const auto& f : featureManager->listFeatures())
                {
                    out << "  " << f.id;
                    if (!f.alias.empty())
                    {
                        out << " (alias: " << f.alias << ")";
                    }
                    out << NEWLINE;
                }
            }
        }
        else
        {
            out << "Invalid action. Use 'on' or 'off'." << NEWLINE;
        }
    }
    else if (args.size() == 3 && args[1] == "mode")
    {
        std::string feature = args[0];
        std::string mode = args[2];
        if (featureManager->setMode(feature, mode))
        {
            out << "Feature '" << feature << "' mode set to '" << mode << "'" << NEWLINE;
            session.SendResponse(out.str());
            return;
        }
        else
        {
            out << "Error: Unknown feature '" << feature << "'." << NEWLINE;
            out << "Available features:" << NEWLINE;
            for (const auto& f : featureManager->listFeatures())
            {
                out << "  " << f.id;
                if (!f.alias.empty())
                {
                    out << " (alias: " << f.alias << ")";
                }
                out << NEWLINE;
            }
        }
    }

    // Usage/help output - only shown for errors or invalid commands
    out << "Usage:" << NEWLINE << "  feature <feature> on|off" << NEWLINE << "  feature <feature> mode <mode>"
        << NEWLINE << "  feature save" << NEWLINE << "  feature" << NEWLINE;
    session.SendResponse(out.str());
}
