#pragma once

/// @file hostinputsession.h
/// @brief The client side of the host controllers without a GUI toolkit (docs/inprogress/2026-10-17-controller-manager
/// ui-ux.md §8, docs/inprogress/2026-09-19-ios-integration/ios-gamecontroller-design.md §3.6): the bound emulator's
/// player connectors, the profiles resolved for the machine, the devices and the loaded program, the game haptics and
/// their gate, the port-read auto decision. unreal-qt's HostControllers and the iOS embed layer drive one each.
///
/// Threading: every method runs on the owner's thread. The notifications it observes (StartObserving) are handed to
/// the owner's Post function, which must run them on that thread.

#ifdef ENABLE_CONTROLLERS

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "debugger/markup/markupcontrol.h"
#include "emulator/io/controllers/ihapticfeed.h"
#include "hostinputcontrol.h"
#include "hostinputservice.h"
#include "profiles/autodecision.h"
#include "profiles/json.h"
#include "profiles/profilestore.h"

class Emulator;

namespace controllers
{

/// The signature hook (C6, D7): the program's signatures, file hash and TR-DOS file set into a ProfileContext (only
/// those fields). A file on disk, or the bytes the guest read with the file's name
struct ProgramSigner
{
    std::function<bool(const std::string& path, ProfileContext& context, std::string& error)> file;
    std::function<bool(const uint8_t* data, size_t size, const std::string& name, ProfileContext& context,
                       std::string& error)>
        bytes;
};

/// What the session tells its owner; any may be empty
struct HostInputSessionEvents
{
    std::function<void(const std::string& text)> notice;       ///< a status line ("This program reads the ...")
    std::function<void(const std::string& text)> autoDecided;  ///< the port reads plugged a device (the toast)
    std::function<void(bool on)> menuKeysChanged;              ///< the whole-keyboard scan started or stopped
    std::function<void()> resolved;                            ///< a Reapply ended
    std::function<void()> gameVideoChanged;                    ///< the resolved `video:` section changed
    std::function<void(const std::string& text)> warning;
};

class HostInputSession
{
public:
    using Post = std::function<void(std::function<void()>)>;

    HostInputSession(HostInputService& service, ProfileStore& profiles, ProgramSigner signer,
                     HostInputSessionEvents events);
    ~HostInputSession();
    HostInputSession(const HostInputSession&) = delete;
    HostInputSession& operator=(const HostInputSession&) = delete;

    /// Observe the program loads (NC_FILE_LOADED, NC_GUEST_PROGRAM), the resets and the breakpoints; @p post runs
    /// each handler on the owner's thread
    void StartObserving(Post post);
    void StopObserving();

    /// The emulator the host devices drive: its ControllerManager samples the service, the haptics feed it
    void Attach(const std::shared_ptr<Emulator>& emulator);
    void Detach();
    Emulator* Attached() const
    {
        return _attached.get();
    }

    HostInputService& Service()
    {
        return _service;
    }
    ProfileStore& Profiles()
    {
        return _profiles;
    }
    /// The user profiles' directory: KeepAutoDecision and SaveUserProfile write there
    void SetUserProfileDir(const std::string& dir)
    {
        _userProfileDir = dir;
    }
    const std::string& UserProfileDir() const
    {
        return _userProfileDir;
    }
    /// Advanced > Debug layer (debug-and-ttd.md §1.6); no Reapply
    void SetDebugLayer(bool on)
    {
        _debugLayer = on;
    }
    bool DebugLayer() const
    {
        return _debugLayer;
    }
    /// The bound instance's context takes its pads into the debugger (the debug profiles apply); no Reapply
    void SetPlayersFollow(bool on)
    {
        _playersFollow = on;
    }
    /// A game profile chosen by hand (empty: by the loaded file); no Reapply
    void SetManualProfile(const std::string& id)
    {
        _manualProfile = id;
    }
    const std::string& ManualProfile() const
    {
        return _manualProfile;
    }
    /// The haptics sources (haptics.md §4): the feed is made again when attached
    void SetSoundHaptics(bool on);
    void SetSoundHapticsDsp(bool on);
    void SetDriveHaptics(bool on);
    void SetDriveHapticsAllowed(bool allowed);

    /// Resolve the profiles and the player connectors again
    void Reapply();
    /// The poll (ui-ux.md §7): the port-read decision and the haptics gate. @p hostActive: the application has the
    /// focus (H-5)
    void Poll(bool hostActive);

    void OnFileLoaded(const std::string& emulatorId, const std::string& path);
    void OnGuestProgram(const std::string& emulatorId, const std::string& path, const std::vector<uint8_t>& data);
    void OnMachineReset();
    void OnBreakpointHit(const std::string& emulatorId);

    const ResolvedProfiles& Resolved() const
    {
        return _resolved;
    }
    /// What the last Reapply resolved for
    const ProfileContext& Context() const
    {
        return _context;
    }
    /// The signatures, file hash and TR-DOS file set of the program loaded last (only those fields)
    const ProfileContext& Program() const
    {
        return _program;
    }
    const std::string& FileName() const
    {
        return _fileName;
    }
    const std::shared_ptr<IHapticFeed>& HapticFeed() const
    {
        return _hapticFeed;
    }
    bool SignaturesOf(const std::string& path, ProfileContext& context, std::string& error) const;

    /// IHostInputOwner::MachineInputs: connectors with their matrix keys, the auto decision, the menu keys and mouse
    /// buttons with why
    JsonValue MachineInputs() const;
    /// The connector a player device drives, chosen by the user ("" automatic, "none" no connector); empty when done,
    /// else the error code with @p message
    std::string ChoosePlayerConnector(const std::string& device, const std::string& connector, std::string& message);
    std::string PlayerChoice(const std::string& device) const;
    void ResetPlayerChoices();
    /// The session's haptics trial (haptics.md §11); empty when done, else the error code with @p message
    std::string SetHapticsTrial(const JsonValue& overlay, std::string& message);
    const JsonValue& HapticsTrial() const
    {
        return _trial;
    }
    const JsonValue& HapticsUnderTrial() const
    {
        return _hapticsUnderTrial;
    }
    /// "Keep" on the auto toast (mapping-and-profiles.md §6.1): a user game profile keyed by the program's signatures
    /// holding the connector and the first pad's pin; false with the reason
    bool KeepAutoDecision(std::string& error);
    /// Validate, write to the user profile directory, add, Reapply
    bool SaveUserProfile(Profile profile, std::string& error);
    /// markup `save` (markupcontrol.h): the user layer and the analysis claims chosen into the memory section of the
    /// profile named, else the applied one, else a new user game profile keyed by the loaded program (as
    /// KeepAutoDecision keys it); then the profile lies over the machine again
    markup::Reply SaveMarkup(Emulator& emulator, const markup::SaveRequest& request);

private:
    void programLoaded(const std::string& emulatorId);
    void assignPlayers(const std::vector<HostDeviceInfo>& devices);
    void applyConnectorPlans();
    void attachHaptics();
    void applyMemoryProfile();
    void updateHapticsGate(bool hostActive);
    void checkAuto();
    void applyAuto(const AutoDecision& decision);
    void resetAuto(const std::string& rule);
    void notice(const std::string& text) const;
    void warning(const std::string& text) const;

    HostInputService& _service;
    ProfileStore& _profiles;
    ProgramSigner _signer;
    HostInputSessionEvents _events;
    std::shared_ptr<Emulator> _attached;
    std::string _userProfileDir;
    bool _debugLayer = false;
    bool _playersFollow = false;
    std::string _manualProfile;
    bool _soundHaptics = false;
    bool _soundHapticsDsp = false;
    bool _driveHaptics = true;
    bool _driveHapticsAllowed = false;

    std::vector<uint64_t> _observers;  ///< by the topics in StartObserving's order
    std::shared_ptr<Post> _post;

    ResolvedProfiles _resolved;
    ProfileContext _context;
    ProfileContext _program;
    std::string _fileName;
    std::shared_ptr<IHapticFeed> _hapticFeed;
    std::string _hapticsKey;  ///< what _hapticFeed was made from: a re-resolve to the same keeps its state
    std::string _videoKey;
    std::map<std::string, std::string> _memoryProfiles;  ///< the profile whose memory section lies over, by emulator
    std::map<HostDeviceId, std::string> _playerChoice;   ///< the user's connector per device ("" none)

    /// The haptics trial: an overlay for the program of _trialSha, in memory only
    JsonValue _trial;
    std::string _trialSha;
    std::string _trialError;
    JsonValue _hapticsUnderTrial;

    /// Latched: the port reads decided the joystick (or a kept game profile holds the connectors) for this program
    bool _autoDone = false;
    bool _keyboardNoticed = false;
    bool _cardNoticed = false;
    int64_t _keyScanLostAt = -1;
    uint64_t _keyBufferReads = 0;
    std::string _autoConnector;
    AutoDecision _decision;
    std::string _menuKeysRule = "off: no whole-keyboard scan seen";
    std::string _mouseButtonsRule = "off: no mouse decided";
    JsonValue _autoReport;
};

/// HostInputControl's view of a session (the automation planes' `controllers` host verbs). The owner may route the
/// manual profile and Reapply through itself (unreal-qt keeps its settings there); by default they go to the session
class HostInputSessionOwner : public IHostInputOwner
{
public:
    struct Hooks
    {
        std::function<void(const std::string& id)> setManualProfile;
        std::function<void()> reapply;
    };

    HostInputSessionOwner(HostInputSession& session, std::string userControllersDir, Hooks hooks = {})
        : _session(session), _userControllersDir(std::move(userControllersDir)), _hooks(std::move(hooks))
    {
    }
    ProfileStore& Profiles() override
    {
        return _session.Profiles();
    }
    ProfileContext Context() const override
    {
        return _session.Context();
    }
    const ResolvedProfiles& Resolved() const override
    {
        return _session.Resolved();
    }
    std::string UserProfileDir() const override
    {
        return _session.UserProfileDir();
    }
    std::string UserControllersDir() const override
    {
        return _userControllersDir;
    }
    std::string ManualProfile() const override
    {
        return _session.ManualProfile();
    }
    void SetManualProfile(const std::string& id) override;
    void Reapply() override;
    HostInputService* Input() override
    {
        return &_session.Service();
    }
    bool SignaturesOf(const std::string& path, ProfileContext& context, std::string& error) override
    {
        return _session.SignaturesOf(path, context, error);
    }
    std::string ChoosePlayerConnector(const std::string& device, const std::string& connector,
                                      std::string& message) override
    {
        return _session.ChoosePlayerConnector(device, connector, message);
    }
    std::string PlayerChoice(const std::string& device) const override
    {
        return _session.PlayerChoice(device);
    }
    std::string SetHapticsTrial(const JsonValue& overlay, std::string& message) override
    {
        return _session.SetHapticsTrial(overlay, message);
    }
    JsonValue HapticsTrial() const override
    {
        return _session.HapticsTrial();
    }
    JsonValue HapticsUnderTrial() const override
    {
        return _session.HapticsUnderTrial();
    }
    JsonValue MachineInputs() const override
    {
        return _session.MachineInputs();
    }

private:
    HostInputSession& _session;
    std::string _userControllersDir;
    Hooks _hooks;
};

}  // namespace controllers

#endif  // ENABLE_CONTROLLERS
