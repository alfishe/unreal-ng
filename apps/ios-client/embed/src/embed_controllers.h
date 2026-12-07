#pragma once

/// @file embed_controllers.h
/// @brief The host game controllers of the embed layer (docs/inprogress/2026-09-19-ios-integration/
/// ios-gamecontroller-design.md §3.3, §3.6): the controllers library's HostInputService with the OS's native backends
/// (GameController on iOS) and the core's HostInputSession, the part of unreal-qt's HostControllers without a GUI
/// (player connectors, profiles for the machine and the loaded program, game haptics and their gate, the port-read
/// auto decision, the automation planes' `controllers` verbs). One worker thread owns them: a 250 ms poll as unreal-qt,
/// the notifications and the host's calls run on it. Without ENABLE_CONTROLLERS every call does nothing.

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Emulator;

class EmbedControllers
{
public:
    static EmbedControllers& Instance();

    /// Start the service and the poll; profiles from <resources>/software (game index) and
    /// <writable>/controllers/profiles (the user's, when it exists)
    void Start(const std::string& resourcesPath, const std::string& writablePath);
    /// Every device removed, the poll stopped, the bound instance released
    void Stop();

    /// Pads drive @p emulator from now on (the last one bound wins)
    void Bind(const std::shared_ptr<Emulator>& emulator);
    /// Release @p emulator if it is the bound one
    void Unbind(const Emulator* emulator);

    /// The app is in the foreground: the game haptics play only then (H-5)
    void SetActive(bool active);

    /// The connected pads' names, in connection order
    std::vector<std::string> DeviceNames();

    ~EmbedControllers();

    struct State;

private:
    EmbedControllers();
    /// Run @p task on the worker and return when it ran (in place on the worker); nothing when it is not running
    void RunSync(const std::function<void()>& task);
    /// Queue @p task for the worker
    void Post(std::function<void()> task);
    std::unique_ptr<State> _state;
};
