#include "featuremanager.h"

#include "emulator/io/joystick/joystick.h"
#include "emulator/io/mouse/mouse.h"
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <iostream>
#include <optional>

#include "3rdparty/message-center/messagecenter.h"
#include "common/inifile.h"
#include "common/modulelogger.h"
#include "common/filehelper.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "emulator/cpu/core.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/soundmanager.h"
#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#endif
#include "emulator/video/screen.h"
#include "emulator/video/viewportcontrol.h"

/// region <Logging>
const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_CORE;
constexpr uint16_t _SUBMODULE = PlatformCoreSubmodulesEnum::SUBMODULE_CORE_FEATURES;
/// endregion </Logging>

FeatureManager::FeatureManager(EmulatorContext* context) : _context(context)
{
    setDefaults();
}

/// @brief Register a new feature with metadata and default values.
/// @param info Feature information structure containing all metadata
void FeatureManager::registerFeature(const FeatureInfo& info)
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _features[info.id] = info;
    if (!info.alias.empty())
    {
        _aliases[info.alias] = info.id;
    }
}

/// @brief Remove a feature by id or alias.
/// @param idOrAlias Unique identifier or alias of the feature to remove
void FeatureManager::removeFeature(const std::string& idOrAlias)
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    auto* feature = findFeature(idOrAlias);
    if (feature)
    {
        _aliases.erase(feature->alias);
        _features.erase(feature->id);
        _dirty = true;
    }
}

/// @brief Remove all features (reset to empty).
void FeatureManager::clear()
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _features.clear();
    _aliases.clear();
    _dirty = true;
}

/// @brief True while the TTD recording lock is held (TimeTravelController engages it
/// on entering Recording and holds it until the session returns to Idle)
bool FeatureManager::isTtdRecordingActive() const
{
    if (_ttdShortcutOverrideActive)
    {
        return true;
    }

    // A black box records without holding acceleration (D29)
    if (_context && _context->pTimeTravelHooks)
    {
        if (_context->pTimeTravelHooks->IsRecording() && _context->pTimeTravelHooks->LocksAcceleration())
            return true;
    }

    return false;
}

bool FeatureManager::debugModeInEffect() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_replayDebugHold || _tapDebugHold)
        return true;
    if (_breakpointDebugHold)
    {
        auto breakpointsIt = _features.find(Features::kBreakpoints);
        if (breakpointsIt != _features.end() && breakpointsIt->second.enabled)
            return true;
    }
    auto debugIt = _features.find(Features::kDebugMode);
    return debugIt != _features.end() && debugIt->second.enabled;
}

void FeatureManager::OnModeChanged(const coordinator::ModeState& /*from*/, const coordinator::ModeState& to)
{
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        if (_replayDebugHold == to.replaying)
            return;
        _replayDebugHold = to.replaying;
    }
    applyDebugMode();
}

void FeatureManager::setTapDebugHold(bool on)
{
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        if (_tapDebugHold == on)
            return;
        _tapDebugHold = on;
    }
    applyDebugMode();
}

bool FeatureManager::tapDebugHold() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return _tapDebugHold;
}

bool FeatureManager::debugCaptureOn() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    for (const char* id : {Features::kCallTrace, Features::kMemoryTracking, Features::kOpcodeProfiler})
    {
        auto it = _features.find(id);
        if (it != _features.end() && it->second.enabled)
            return true;
    }
    return false;
}

void FeatureManager::setBreakpointDebugHold(bool on)
{
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        if (_breakpointDebugHold == on)
            return;
        _breakpointDebugHold = on;
    }
    applyDebugMode();
}

void FeatureManager::setCardTightHold(bool on)
{
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        if (_cardTightHold == on)
            return;
        _cardTightHold = on;
    }
    applyDebugMode();
}

bool FeatureManager::cardTightHold() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return _cardTightHold;
}

bool FeatureManager::breakpointDebugHold() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return _breakpointDebugHold;
}

void FeatureManager::applyDebugMode()
{
    if (!_context || !_context->pCore)
        return;
    // As onFeatureChanged: the emulation thread reads the debug flag, the memory interface and the tracker's buffers
    // without locks, so switch them with the CPU held (the tracker frees its counters when the debug mode goes off).
    // Free on the loop thread (the haptic probes arm at a frame end) and under a hold (a TTD replay's operation)
    std::optional<Emulator::CpuHold> hold;
    if (_context->pEmulator)
        hold.emplace(*_context->pEmulator, "debug mode");
    _context->pCore->GetZ80()->isDebugMode = debugModeInEffect();
    _context->pCore->GetZ80()->cardTight = cardTightHold();
    _context->pCore->SelectMemoryInterface();  // the debug path, contended where the machine is
    if (Memory* memory = _context->pCore->GetMemory())
        memory->UpdateFeatureCache();
}

bool FeatureManager::isRzxBound() const
{
    // The IN hook is set by the player and by the recorder alike
    return _context && _context->rzxIn != nullptr;
}

bool FeatureManager::isTtdTimelineBound() const
{
    if (isTtdRecordingActive())
        return true;
    if (!_context)
        return false;
    if (_context->ttdReplayActive)
        return true;
    return _context->pTimeTravelHooks &&
           _context->pTimeTravelHooks->GetState() == ttd::TTDSessionState::Detached;
}

bool FeatureManager::ttdRecordsShortcuts() const
{
    return _context && _context->pTimeTravelHooks && _context->pTimeTravelHooks->RecordsShortcuts();
}

bool FeatureManager::ttdLocksTurboMode() const
{
    return isTtdRecordingActive() && !ttdRecordsShortcuts();
}

bool FeatureManager::ttdLocksFastLoader(const std::string& id) const
{
    // Fast disk also compresses the WD1793's timing outside its trap (WD1793::isFastDiskArmed): no edit records
    // that, a replay with it off would run another FDC. Held for every recording, a black box too
    if (id == Features::kFastDisk)
        return isTtdTimelineBound() || (_context && _context->pTimeTravelHooks && _context->pTimeTravelHooks->IsRecording());
    if (!isTtdTimelineBound())
        return false;
    // The engine records the tape trap as an edit, and turbo tape only takes the pacing away: the live head of a
    // recording keeps them, a replay applies the edits instead (and the machine sitting in history keeps them off
    // until it records again)
    return !(ttdRecordsShortcuts() && _context->pTimeTravelHooks->IsRecording() && !_context->ttdReplayActive);
}

void FeatureManager::onTtdRecordingStarted()
{
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        _ttdShortcutOverrideActive = true;
    }
    // Notify outside the lock (see setFeature): the caches it refreshes take the CPU and their own locks, which
    // ask this manager back (PortDecoder::UpdateFeatureCache -> isEnabled): a lock-order inversion under it
    onFeatureChanged(Features::kTimeTravel);
}

void FeatureManager::onTtdRecordingStopped()
{
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        _ttdShortcutOverrideActive = false;
    }
    // Notify outside the lock (see onTtdRecordingStarted)
    onFeatureChanged(Features::kTimeTravel);
}

/// @brief Set feature enabled/disabled by id or alias.
/// @param idOrAlias Unique identifier or alias of the feature
/// @param enabled Whether to enable or disable the feature
/// @return true if the feature was found and updated, false if feature not found
bool FeatureManager::setFeature(const std::string& idOrAlias, bool enabled)
{
    std::string requestedId;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        if (const auto* feature = findFeature(idOrAlias))
            requestedId = feature->id;
    }
    ttd::ITimeTravelHooks* ttd = _context ? _context->pTimeTravelHooks : nullptr;

    // FR-17: switching time travel or debug mode off stops a recording cleanly first,
    // instead of refusing. Outside the lock: the stop parks the machine, whose thread
    // may need it
    if (!enabled && ttd && (requestedId == Features::kTimeTravel || requestedId == Features::kDebugMode) &&
        ttd->IsRecording())
        ttd->StopForFeatureChange(requestedId.c_str());

    std::string changedId;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        auto* feature = findFeature(idOrAlias);
        if (feature)
        {
            const std::string& id = feature->id;

            // Block enabling the fast-disk / fast-tape / turbo-tape shortcuts while the
            // machine is bound to a TTD timeline (they change what the guest code does,
            // so a replay would diverge), and turbo mode while recording (a recorded run
            // must reflect real timing)
            const std::string refusal = refusalReason(id, enabled);
            if (!refusal.empty())
            {
                if (_context && _context->pModuleLogger)
                {
                    _context->pModuleLogger->Warning(_MODULE, _SUBMODULE, "setFeature('%s', %s) refused: %s",
                                                     id.c_str(), enabled ? "on" : "off", refusal.c_str());
                }
                return false;
            }

            // Contention changes the machine's timing in both directions: a timeline recorded with one
            // setting replays only with the same one
            if (id == Features::kContention && enabled != feature->enabled && isTtdTimelineBound())
            {
                if (_context && _context->pModuleLogger)
                {
                    _context->pModuleLogger->Warning(_MODULE, _SUBMODULE,
                        "Cannot change '%s' while the machine is bound to a TTD timeline", id.c_str());
                }
                return false;
            }

            bool wasEnabled = feature->enabled;
            bool valueChanged = (wasEnabled != enabled);
            feature->enabled = enabled;

            // Log the feature state change
            if (_context && _context->pModuleLogger)
            {
                if (valueChanged)
                {
                    _context->pModuleLogger->Info(_MODULE, _SUBMODULE,
                        "Feature '%s' changed: %s -> %s",
                        feature->id.c_str(),
                        wasEnabled ? "ON" : "OFF",
                        enabled ? "ON" : "OFF");
                }
            }

            // Auto-enable master debugmode when enabling any debug subfeature
            // This ensures breakpoints/calltrace/memorytracking work as expected
            if (enabled)
            {
                if (id == Features::kBreakpoints || id == Features::kCallTrace || id == Features::kMemoryTracking ||
                    id == Features::kTimeTravel)
                {
                    auto* master = findFeature(Features::kDebugMode);
                    if (master && !master->enabled)
                    {
                        master->enabled = true;
                        valueChanged = true;

                        // Log the auto-enabled master feature
                        if (_context && _context->pModuleLogger)
                        {
                            _context->pModuleLogger->Info(_MODULE, _SUBMODULE,
                                "Feature '%s' auto-enabled (required by '%s')",
                                Features::kDebugMode,
                                feature->id.c_str());
                        }
                    }
                }
            }

            // Always call onFeatureChanged() to ensure caches are synchronized,
            // even if the value didn't change. This handles the edge case where
            // UpdateFeatureCache() was never called during initialization.
            // Only mark dirty if value actually changed (for persistence purposes).
            if (valueChanged)
            {
                _dirty = true;
            }

            changedId = feature->id;
        }
        else
        {
            // Feature not found - log warning
            if (_context && _context->pModuleLogger)
            {
                _context->pModuleLogger->Warning(_MODULE, _SUBMODULE,
                    "Feature '%s' not found", idOrAlias.c_str());
            }
            return false;
        }
    }

    // Notify outside the lock: observers may query FeatureManager back and the
    // cascade refreshes subsystem caches
    onFeatureChanged(changedId);

    return true;
}

/// @brief Set mode for a feature by id or alias.
/// @param idOrAlias Unique identifier or alias of the feature
/// @param mode New mode to set for the feature
/// @return true if the feature was found and updated, false if feature not found
bool FeatureManager::setMode(const std::string& idOrAlias, const std::string& mode)
{
    std::unique_lock<std::recursive_mutex> lock(_mutex);
    auto* feature = findFeature(idOrAlias);
    if (feature && feature->mode != mode)
    {
        feature->mode = mode;
        _dirty = true;
        std::string changedId = feature->id;
        lock.unlock();

        // Notify outside the lock (see setFeature)
        onFeatureChanged(changedId);
        return true;
    }
    else if (feature)
    {
        // Feature found but no change needed
        return true;
    }
    else
    {
        // Feature not found
        return false;
    }
}

/// @brief Get mode for a feature by id or alias.
/// @param idOrAlias Unique identifier or alias of the feature
/// @return Current mode of the feature, or empty string if not found
std::string FeatureManager::getMode(const std::string& idOrAlias) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    const auto* feature = findFeature(idOrAlias);
    return feature ? feature->mode : "";
}

/// @brief Query if a feature is enabled by id or alias.
/// @param idOrAlias Unique identifier or alias of the feature
/// @return true if the feature is enabled, false otherwise or if not found
bool FeatureManager::isEnabled(const std::string& idOrAlias) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    const auto* feature = findFeature(idOrAlias);
    if (!feature)
        return false;

    return feature->enabled && !isMaskedByTtd(feature->id);
}

bool FeatureManager::isChosen(const std::string& idOrAlias) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    const auto* feature = findFeature(idOrAlias);
    return feature && feature->enabled;
}

FeatureManager::FeatureDetail FeatureManager::detail(const std::string& idOrAlias) const
{
    FeatureDetail out;
    std::string id;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        const FeatureInfo* feature = findFeature(idOrAlias);
        if (feature == nullptr)
            return out;
        id = feature->id;
    }
    if (id == Features::kSectionTimer)
    {
        const SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(_context);
        if (timer == nullptr)
            return out;
        SectionTimerAnalyzer::OpcodeMarkers markers;
        const std::vector<SectionTimerAnalyzer::Section> pairs = timer->ListPairs(&markers);
        const bool active = timer->IsActive();
        out.text = markers.text;
        if (isEnabled(Features::kSectionTimer))
            out.text += std::string("; the timer is ") + (active ? "running" : "stopped") + " with " +
                        std::to_string(pairs.size()) + " marker pair(s)";
        out.json = SectionTimerAnalyzer::PairsJson(pairs, markers, active);
    }
    return out;
}

std::string FeatureManager::refusalReason(const std::string& idOrAlias, bool enabled) const
{
    std::string id;
    bool current = false;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        const auto* feature = findFeature(idOrAlias);
        if (!feature)
            return {};
        id = feature->id;
        current = feature->enabled;
    }

    // Either direction swaps the fitted General Sound card (FR-4)
    if (id == Features::kGSLightweight)
    {
        coordinator::IMachineOps* ops = _context ? _context->pMachineOps : nullptr;
        const bool gsFitted = _context && _context->pSoundManager && _context->pSoundManager->getGeneralSound();
        if (!ops || !gsFitted)
            return {};
        coordinator::MachineOp op;
        op.kind = coordinator::OpKind::GsCardSwitch;
        return ops->WouldRefuse(op).reason;
    }

    // The esxDOS mode changes what RST $08 does in both directions: a recorded run replays only with the same one
    if (id == Features::kEsxDos && enabled != current && (isTtdTimelineBound() || isRzxBound()))
    {
        return "Cannot change " + id + " while TTD is recording or replaying history, or an RZX recording plays or is made: it "
               "changes what the guest code does. Stop the recording, or leave the history, first.";
    }

    // The two engines of the WD1793 differ in timing, and a recording holds the state of one of them
    if (id == Features::kFdcMicrocode && enabled != current && (isTtdTimelineBound() || isTtdRecordingActive() || isRzxBound()))
    {
        return "Cannot change " + id + " while TTD is recording or replaying history, or an RZX recording plays or is made: the "
               "disk controller would run with another timing. Stop the recording, or leave the history, first.";
    }

    // Switching timetravel or debugmode off is never refused: setFeature stops a
    // recording cleanly first (FR-17)
    if (!enabled)
        return {};

    if ((id == Features::kFastDisk || id == Features::kFastTape || id == Features::kTurboTape) && isRzxBound())
    {
        return "Cannot enable " + id + " while an RZX recording plays or is being made: it changes what the guest "
               "code does, so a playback would leave the recorded path. Stop the playback or the recording first.";
    }
    if ((id == Features::kFastDisk || id == Features::kFastTape || id == Features::kTurboTape) && ttdLocksFastLoader(id))
    {
        return "Cannot enable " + id + " while TTD is recording or replaying history: it changes what the guest "
               "code does, so the replay would no longer match the recording. Stop the recording, or leave the "
               "history, first.";
    }
    if (id == Features::kTurboMode && ttdLocksTurboMode())
    {
        return "Cannot enable turbo mode while TTD is recording: a recording must show the code running at real "
               "speed. Stop the recording first.";
    }
    return {};
}

bool FeatureManager::hasFeature(const std::string& idOrAlias) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return findFeature(idOrAlias) != nullptr;
}

bool FeatureManager::isMaskedByTtd(const std::string& id) const
{
    // Shortcuts read as OFF for the whole timeline binding (recording, replay, Detached);
    // turbo mode only while recording
    if (id == Features::kFastDisk || id == Features::kFastTape || id == Features::kTurboTape)
        return ttdLocksFastLoader(id) || isRzxBound();
    if (id == Features::kTurboMode)
        return ttdLocksTurboMode();
    return false;
}

/// @brief Engage/disengage Core turbo mode to match the 'turbomode' feature and the
/// current TTD-recording gate (see header doc). Idempotent.
void FeatureManager::syncTurboModeWithTtdState()
{
    if (!_context || !_context->pCore)
        return;

    bool wantsTurbo = false;
    bool withAudio = _context->config.turbo_mode_audio;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        const auto* tm = findFeature(Features::kTurboMode);
        wantsTurbo = tm && tm->enabled;
    }

    // Recording forces turbo off regardless of the stored desired state; the
    // desired state itself is left untouched so it can be restored verbatim
    // once recording stops (same masking approach as isEnabled() above).
    if (ttdLocksTurboMode())
        wantsTurbo = false;

    if (_context->pCore->IsTurboMode() != wantsTurbo)
    {
        if (wantsTurbo)
            _context->pCore->EnableTurboMode(withAudio);
        else
            _context->pCore->DisableTurboMode();
    }
}

/// @brief List all features and their metadata.
/// @return Vector containing FeatureInfo for all registered features
std::vector<FeatureManager::FeatureInfo> FeatureManager::listFeatures() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    std::vector<FeatureInfo> out;
    for (const auto& kv : _features)
    {
        // The state in effect, as isEnabled() reports it (TTD may force a feature off)
        out.push_back(kv.second);
        if (isMaskedByTtd(kv.second.id))
            out.back().enabled = false;
    }

    return out;
}

/// @brief Set all features to their default values (for startup/reset).
/// Registers default features with their initial states.
void FeatureManager::setDefaults()
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);

    // Example: register default features here. Extend as needed.
    clear();

    registerFeature({Features::kDebugMode,
                     Features::kDebugModeAlias,
                     Features::kDebugModeDesc,
                     false,
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryDebug});
    registerFeature({Features::kMemoryTracking,
                     Features::kMemoryTrackingAlias,
                     Features::kMemoryTrackingDesc,
                     false,
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryAnalysis});
    registerFeature({Features::kBreakpoints,
                     Features::kBreakpointsAlias,
                     Features::kBreakpointsDesc,
                     false,
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryDebug});
    registerFeature({Features::kCallTrace,
                     Features::kCallTraceAlias,
                     Features::kCallTraceDesc,
                     false,
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryAnalysis});
    registerFeature({Features::kSoundGeneration,
                     Features::kSoundGenerationAlias,
                     Features::kSoundGenerationDesc,
                     true,
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});
    registerFeature({Features::kSoundHQ,
                     Features::kSoundHQAlias,
                     Features::kSoundHQDesc,
                     true,
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});
    registerFeature({Features::kScreenHQ,
                     Features::kScreenHQAlias,
                     Features::kScreenHQDesc,
                     true,  // ON by default - demo compatibility
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});
    registerFeature({Features::kRecording,
                     Features::kRecordingAlias,
                     Features::kRecordingDesc,
                     false,  // OFF by default - heavy functionality
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});
    registerFeature({Features::kSharedMemory,
                     Features::kSharedMemoryAlias,
                     Features::kSharedMemoryDesc,
                     false,  // OFF by default - opt-in for external tool access
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});
    registerFeature({Features::kOpcodeProfiler,
                     Features::kOpcodeProfilerAlias,
                     Features::kOpcodeProfilerDesc,
                     false,  // OFF by default - analysis feature
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryAnalysis});
    registerFeature({Features::kTimeTravel,
                     Features::kTimeTravelAlias,
                     Features::kTimeTravelDesc,
                     false,  // OFF by default - heavy feature, opt-in
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryDebug});
    registerFeature({Features::kOverscan,
                     Features::kOverscanAlias,
                     Features::kOverscanDesc,
                     false,  // OFF by default - Pentagon only, demo development
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});
    registerFeature({Features::kPortTrace,
                     Features::kPortTraceAlias,
                     Features::kPortTraceDesc,
                     false,  // OFF by default - diagnostic feature, opt-in
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryDebug});
    registerFeature({Features::kDeviceAccess,
                     Features::kDeviceAccessAlias,
                     Features::kDeviceAccessDesc,
                     false,  // OFF by default (owner 2026-11-02): always-on only after the hot-path A/B
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryAnalysis});
    registerFeature({Features::kZXDLSS,
                     Features::kZXDLSSAlias,
                     Features::kZXDLSSDesc,
                     false,  // OFF by default - analysis data, costs render time when on
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryAnalysis});
    registerFeature({Features::kFastTape,
                     Features::kFastTapeAlias,
                     Features::kFastTapeDesc,
                     true,  // ON by default - instant loads are the expected behavior
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kTurboTape,
                     Features::kTurboTapeAlias,
                     Features::kTurboTapeDesc,
                     true,  // ON by default - the trap stays instant for vanilla blocks; warp picks up
                            // every signal-path block and ends itself (read-gap watchdog / end-of-tape)
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kFastDisk,
                     Features::kFastDiskAlias,
                     Features::kFastDiskDesc,
                     true,  // ON by default - compressed FDC timing and ROM loop traps
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kTurboMode,
                     Features::kTurboModeAlias,
                     Features::kTurboModeDesc,
                     false,  // OFF by default - opt-in max-speed run
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kHud,
                     Features::kHudAlias,
                     Features::kHudDesc,
                     false,  // OFF by default - opt-in on UI and automation
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kKempstonMouse,
                     Features::kKempstonMouseAlias,
                     Features::kKempstonMouseDesc,
                     true,  // ON by default - whether a mouse is fitted is decided by the machine config
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kKempstonJoystick,
                     Features::kKempstonJoystickAlias,
                     Features::kKempstonJoystickDesc,
                     true,  // ON by default - whether a joystick is fitted is decided by the machine config
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kNetwork,
                     Features::kNetworkAlias,
                     Features::kNetworkDesc,
                     true,  // ON by default - whether a card is fitted is decided by the machine config
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kContention,
                     Features::kContentionAlias,
                     Features::kContentionDesc,
                     true,  // ON by default - the machine's hardware timing
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kTTDRestart,
                     Features::kTTDRestartAlias,
                     Features::kTTDRestartDesc,
                     false,  // OFF by default - an operation that ends a TTD session leaves the machine unrecorded
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryDebug});

    registerFeature({Features::kEsxDos,
                     Features::kEsxDosAlias,
                     Features::kEsxDosDesc,
                     false,  // OFF by default - the board runs RST $08 through its ROM
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kFdcMicrocode,
                     Features::kFdcMicrocodeAlias,
                     Features::kFdcMicrocodeDesc,
                     true,  // ON by default - the state machine stays for comparison and for time travel sessions recorded with it
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kEspJit,
                     Features::kEspJitAlias,
                     Features::kEspJitDesc,
                     true,  // ON by default - the interpreter is the fallback
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kLowLatency,
                     Features::kLowLatencyAlias,
                     Features::kLowLatencyDesc,
                     false,  // OFF by default: picture and sound in sync; Steam Deck Game Mode turns it on
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    registerFeature({Features::kSectionTimer,
                     Features::kSectionTimerAlias,
                     Features::kSectionTimerDesc,
                     false,  // OFF by default: zero cost when not used (owner 2026-11-30); never loaded from the file
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryAnalysis});

    registerFeature({Features::kGSLightweight,
                     Features::kGSLightweightAlias,
                     Features::kGSLightweightDesc,
                     false,  // OFF by default - [SOUND] GSType decides the fitted personality
                     "",
                     {Features::kStateOff, Features::kStateOn},
                     Features::kCategoryPerformance});

    _dirty = false;
}

/// @brief Load feature states from features.ini (UTF-8). If missing, uses defaults.
/// @param path Path to the features.ini file
bool FeatureManager::setInitialState(const std::string& idOrAlias, bool enabled)
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    FeatureInfo* feature = findFeature(idOrAlias);
    if (feature == nullptr)
        return false;
    feature->enabled = enabled;
    return true;
}

void FeatureManager::loadFromFile(const std::string& path)
{
    if (!std::filesystem::exists(FileHelper::ToFsPath(path)))
    {
        return;
    }

    IniFile ini;
    if (!ini.LoadFile(path))
    {
        std::cerr << "Failed to load " << path << std::endl;
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);

        // Traverse all sections (feature ids) in the file
        const std::vector<std::string> sections = ini.GetAllSections();
        for (const std::string& section : sections)
        {
            auto it = _features.find(section);
            if (it == _features.end())
                continue;  // Only override registered features
            if (section == Features::kOverscan)
                continue;  // the machine's frame, not a preference: it starts with the machine's mode
            if (section == Features::kSectionTimer)
                continue;  // a measurement, not a preference: every session starts with it off
            FeatureInfo& f = it->second;

            const char* state = ini.GetValue(section.c_str(), "state", nullptr);
            if (state)
            {
                std::string s = state;
                std::transform(s.begin(), s.end(), s.begin(), ::tolower);
                f.enabled = (s == Features::kStateOn || s == "true" || s == "1");
            }

            const char* mode = ini.GetValue(section.c_str(), "mode", nullptr);
            if (mode)
            {
                f.mode = mode;
            }
        }

        // Features state fully match the settings file
        _dirty = false;
    }

    // Recalculate all cached flags (empty featureId = bulk reload from file)
    onFeatureChanged();
}

/// @brief Save current feature states to features.ini (UTF-8).
/// @param path Path where to save the features.ini file
void FeatureManager::saveToFile(const std::string& path) const
{
    IniFile ini;

    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        for (const auto& [id, f] : _features)
        {
            ini.SetValue(id.c_str(), "state", f.enabled ? Features::kStateOn : Features::kStateOff);
            ini.SetValue(id.c_str(), "mode", f.mode.c_str());
        }

        _dirty = false;
    }

    if (!ini.SaveFile(path))
    {
        std::cerr << "Failed to save " << path << std::endl;
    }
}

/// @brief Call when a feature state or mode changes. Triggers save if needed.
/// Posts NC_FEATURE_CHANGED as the last step so consumers see consistent cached state.
/// @param changedFeatureId The canonical ID of the feature that changed, or empty for bulk reload.
void FeatureManager::onFeatureChanged(const std::string& changedFeatureId)
{
    // The machine caches below (memory interface, contention, Z80 / screen / port decoder caches) are read by the
    // emulation thread without locks: refresh them with the CPU held. Free when the machine is not running or the
    // caller already holds the CPU (the loop thread, a nested hold); TSan, the GUI toggling a feature mid-frame
    std::optional<Emulator::CpuHold> hold;
    if (_context && _context->pEmulator)
        hold.emplace(*_context->pEmulator, "feature change");

    // Update the feature cache in Memory class if it exists
    if (_context && _context->pCore && _context->pCore->GetMemory())
    {
        _context->pCore->GetMemory()->UpdateFeatureCache();

        // Synchronize master switch with feature changes (a replay's hold stays: debugModeInEffect)
        _context->pCore->GetZ80()->isDebugMode = debugModeInEffect();
    _context->pCore->GetZ80()->cardTight = cardTightHold();

        // Switch memory interface based on debug mode and the machine's contention (with its switch)
        _context->pCore->SetContentionSwitch(isEnabled(Features::kContention));  // re-selects the interface

        // Update Z80 feature cache (opcode profiler etc.)
        _context->pCore->GetZ80()->UpdateFeatureCache();
    }

    // Update feature cache in SoundManager if it exists
    if (_context && _context->pSoundManager)
    {
        _context->pSoundManager->UpdateFeatureCache();
    }

#ifdef ENABLE_RECORDING
    // Update feature cache in RecordingManager if it exists
    if (_context && _context->pRecordingManager)
    {
        _context->pRecordingManager->UpdateFeatureCache();
    }
#endif

    // Kempston Mouse fitting follows the kempstonmouse feature
    if (_context && _context->pMouse)
    {
        _context->pMouse->ApplyConfiguration();
    }

    // Kempston joystick fitting follows the kempstonjoystick feature
    if (_context && _context->pJoystick)
    {
        _context->pJoystick->ApplyConfiguration();
    }

    // The WD1793's engine follows the fdcmicrocode feature
    if (_context && _context->pBetaDisk)
    {
        _context->pBetaDisk->ApplyConfiguration();
    }

    // Network adapters follow the network feature
    if (_context && _context->pCore)
    {
        _context->pCore->ApplyNetworkConfiguration();
    }

    // Update feature cache in Screen (for ScreenHQ toggle) if it exists
    if (_context && _context->pScreen)
    {
        _context->pScreen->UpdateFeatureCache();
    }

    // Notify TTD manager of feature changes (for memory deallocation on disable)
    if (_context && _context->pTimeTravelHooks)
    {
        _context->pTimeTravelHooks->UpdateFeatureCache();
    }

    // Update port trace recorder cache in PortDecoder (instantiates/releases the
    // recorder when the porttrace feature is toggled)
    if (_context && _context->pPortDecoder)
    {
        _context->pPortDecoder->UpdateFeatureCache();
    }
    hold.reset();

    // General turbo (max speed) mode: push the desired state into Core when the
    // 'turbomode' feature itself changes, or when TTD recording starts/stops
    // (which changes 'timetravel'). Deliberately NOT run on every feature change:
    // other code (TapeTurboController) engages/disengages Core turbo directly for
    // its own reasons, and an unconditional sync here would stomp on that turbo
    // state every time an unrelated feature is toggled.
    if (changedFeatureId == Features::kTurboMode || changedFeatureId == Features::kTimeTravel)
    {
        syncTurboModeWithTtdState();
    }

    // The section timer follows its feature: on starts it with the default markers, off stops it and frees its
    // memory (out of the CPU hold above: the timer arms its taps with its own)
    if (changedFeatureId == Features::kSectionTimer)
    {
        if (SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(_context))
            timer->OnFeatureChanged(isEnabled(Features::kSectionTimer));
    }

    // The feature `overscan` is the switch of the Pentagon's overscan frame (the WebAPI route, View > Overscan, the
    // catalogue's video.overscan_toggle): the frame follows it, with the viewport the GUI picks. A machine without the
    // frame keeps it off (Emulator::SetOverscanMode sets it back to the frame's mode)
    if (changedFeatureId == Features::kOverscan && _context && _context->pEmulator)
    {
        Emulator* emulator = _context->pEmulator;
        const bool on = isEnabled(Features::kOverscan);
        if (emulator->IsOverscanMode() != on)
            VideoViewport::SetOverscan(*emulator, on);
        if (emulator->IsOverscanMode() != on)
            setFeature(Features::kOverscan, emulator->IsOverscanMode());  // no frame here: the switch says so
    }

    // No file is written here: a switch is this instance's state. features.ini is written only when asked
    // (`feature save`) and read by no start-up path, so an automatic write only left the file in whatever folder the
    // process ran from (every instance, tests, tools)

    // Post NC_FEATURE_CHANGED — AFTER all caches are updated.
    // Consumers see consistent cached state when their observer fires.
    if (_context)
    {
        bool featureEnabled = false;
        if (!changedFeatureId.empty())
        {
            std::lock_guard<std::recursive_mutex> lock(_mutex);
            const auto* f = findFeature(changedFeatureId);
            featureEnabled = f ? f->enabled : false;
        }

        MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
        // Observers only read the payload inside their handler (verified:
        // HudModel and the notification tests copy the values out), so
        // ownership can be transferred to the dispatched Message
        messageCenter.Post(NC_FEATURE_CHANGED,
            new FeatureChangedPayload(_context->emulatorId, changedFeatureId, featureEnabled), true);
    }
}

/// @brief Find a feature by id or alias (mutable).
/// @param idOrAlias Unique identifier or alias of the feature
/// @return Pointer to the FeatureInfo if found, nullptr otherwise
FeatureManager::FeatureInfo* FeatureManager::findFeature(const std::string& idOrAlias)
{
    // Try to find the feature by its canonical id
    auto it = _features.find(idOrAlias);
    if (it != _features.end())
        return &it->second;

    // If not found, try to resolve as an alias
    auto ait = _aliases.find(idOrAlias);
    if (ait != _aliases.end())
    {
        // Look up the canonical id from the alias and return the feature if it exists
        auto fit = _features.find(ait->second);
        if (fit != _features.end())
            return &fit->second;
    }

    // Feature not found
    return nullptr;
}

/// @brief Find a feature by id or alias (const).
/// @param idOrAlias Unique identifier or alias of the feature
/// @return Pointer to the const FeatureInfo if found, nullptr otherwise
const FeatureManager::FeatureInfo* FeatureManager::findFeature(const std::string& idOrAlias) const
{
    // Try to find the feature by its canonical id
    auto it = _features.find(idOrAlias);
    if (it != _features.end())
        return &it->second;

    // If not found, try to resolve as an alias
    auto ait = _aliases.find(idOrAlias);
    if (ait != _aliases.end())
    {
        // Look up the canonical id from the alias and return the feature if it exists
        auto fit = _features.find(ait->second);
        if (fit != _features.end())
            return &fit->second;
    }

    // Feature not found
    return nullptr;
}