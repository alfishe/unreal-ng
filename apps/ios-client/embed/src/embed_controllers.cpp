#include "embed_controllers.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <filesystem>
#include <mutex>
#include <thread>

#include "common/logger.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"

#ifdef ENABLE_CONTROLLERS
#include "devicedatabase.h"
#include "emulator/io/controllers/hostinputsession.h"
#include "hostinputcontrol.h"
#include "hostinputservice.h"
#include "profiles/profilestore.h"
#include "router/inputrouter.h"
#ifdef ENABLE_SWSIGNATURE
#include "profilesigner.h"
#endif

using namespace controllers;
#endif

struct EmbedControllers::State
{
    std::mutex mutex;  // tasks, stopping, worker id
#ifdef ENABLE_CONTROLLERS
    // Owned by the worker thread from Start to Stop: only tasks on it touch them
    std::unique_ptr<HostInputService> service;
    ProfileStore profiles;
    std::unique_ptr<HostInputSession> session;
    std::unique_ptr<HostInputSessionOwner> owner;
    uint64_t serviceRevision = ~0ull;
    uint64_t machineRevision = ~0ull;

    std::thread worker;
    std::thread::id workerId;
    std::condition_variable wake;
    std::deque<std::function<void()>> tasks;
    bool stopping = false;
    std::atomic<bool> active{true};
#endif
};

EmbedControllers& EmbedControllers::Instance()
{
    static EmbedControllers* instance = new EmbedControllers();  // never destroyed: Stop releases what it holds
    return *instance;
}

EmbedControllers::EmbedControllers() : _state(std::make_unique<State>()) {}

EmbedControllers::~EmbedControllers()
{
    Stop();
}

#ifdef ENABLE_CONTROLLERS
namespace
{

bool IsPlayer(const HostDeviceInfo& device)
{
    return device.family != "keyboard" && device.family != "mouse" &&
           DeviceDatabase::Active()->ForFamily(device.family, device.layout).player;
}

/// The poll (ui-ux.md §7): profiles and player connectors again when a device or the machine's connectors changed,
/// then the port-read decision and the haptics gate
void Tick(EmbedControllers::State& s)
{
    if (!s.session)
        return;
    uint64_t machine = 0;
    if (Emulator* emulator = s.session->Attached())
        if (EmulatorContext* context = emulator->GetContext(); context != nullptr && context->pControllerManager)
            machine = context->pControllerManager->Revision();
    if (s.service->Revision() != s.serviceRevision || machine != s.machineRevision)
    {
        s.serviceRevision = s.service->Revision();
        s.machineRevision = machine;
        if (s.session->Attached() != nullptr)
            s.session->Reapply();
    }
    s.session->Poll(s.active.load());
}

}  // namespace
#endif

void EmbedControllers::Post(std::function<void()> task)
{
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.stopping || !s.worker.joinable())
            return;
        s.tasks.push_back(std::move(task));
    }
    s.wake.notify_all();
#else
    (void)task;
#endif
}

void EmbedControllers::RunSync(const std::function<void()>& task)
{
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    if (std::this_thread::get_id() == s.workerId)
    {
        task();
        return;
    }
    std::mutex doneMutex;
    std::condition_variable doneWake;
    bool done = false;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.stopping || !s.worker.joinable())
            return;
        s.tasks.push_back([&] {
            task();
            std::lock_guard<std::mutex> doneLock(doneMutex);
            done = true;
            doneWake.notify_all();
        });
    }
    s.wake.notify_all();
    std::unique_lock<std::mutex> doneLock(doneMutex);
    doneWake.wait(doneLock, [&] { return done; });
#else
    (void)task;
#endif
}

void EmbedControllers::Start(const std::string& resourcesPath, const std::string& writablePath)
{
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.worker.joinable())
            return;
        s.stopping = false;
        s.tasks.clear();
        s.worker = std::thread([this] {
            State& st = *_state;
            std::unique_lock<std::mutex> lock(st.mutex);
            st.workerId = std::this_thread::get_id();
            auto next = std::chrono::steady_clock::now();
            while (true)
            {
                while (!st.tasks.empty())
                {
                    std::function<void()> task = std::move(st.tasks.front());
                    st.tasks.pop_front();
                    lock.unlock();
                    task();
                    lock.lock();
                }
                if (st.stopping)
                    break;
                const auto now = std::chrono::steady_clock::now();
                if (now >= next)
                {
                    lock.unlock();
                    Tick(st);
                    lock.lock();
                    next = now + std::chrono::milliseconds(250);
                    continue;  // tasks posted meanwhile run first
                }
                st.wake.wait_until(lock, next, [&st] { return st.stopping || !st.tasks.empty(); });
            }
        });
    }
    const std::string user = writablePath.empty() ? std::string()
                                                  : (std::filesystem::path(writablePath) / "controllers").string();
    RunSync([&s, resourcesPath, user, this] {
        std::vector<std::string> errors;
        const std::string profilesDir = user.empty() ? std::string() : user + "/profiles";
        std::error_code ec;
        if (!profilesDir.empty() && std::filesystem::is_directory(profilesDir, ec))
            s.profiles.LoadDirectory(profilesDir, ProfileScope::User, errors);
        if (!resourcesPath.empty())
            s.profiles.OpenGames(resourcesPath + "/software", errors);
        for (const std::string& error : errors)
            LOGWARNING("controllers: %s", error.c_str());

        s.service = std::make_unique<HostInputService>();
        HostInputSessionEvents events;
        events.notice = [](const std::string& text) { LOGINFO("controllers: %s", text.c_str()); };
        events.autoDecided = [](const std::string& text) { LOGINFO("controllers: auto: %s", text.c_str()); };
        events.warning = [](const std::string& text) { LOGWARNING("controllers: %s", text.c_str()); };
        ProgramSigner signer;
#ifdef ENABLE_SWSIGNATURE
        signer = unrealng::swsignature::ProfileSigner();
#endif
        s.session = std::make_unique<HostInputSession>(*s.service, s.profiles, std::move(signer), std::move(events));
        s.session->SetUserProfileDir(profilesDir);
        s.session->StartObserving([this](std::function<void()> task) { Post(std::move(task)); });
        s.owner = std::make_unique<HostInputSessionOwner>(*s.session, user);
        // The automation planes' `controllers` host verbs run on the worker
        HostInputControl::SetOwner(s.owner.get(), [this](const std::function<void()>& task) { RunSync(task); });

        s.service->StartNative();
        for (const BackendProbe& probe : s.service->Probe())
            if (!probe.running)
                LOGWARNING("controllers: backend %s did not start: %s", probe.name.c_str(), probe.reason.c_str());
    });
#else
    (void)resourcesPath;
    (void)writablePath;
#endif
}

void EmbedControllers::Stop()
{
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.worker.joinable())
            return;
    }
    RunSync([&s] {
        HostInputControl::SetOwner(nullptr);
        s.owner.reset();
        s.session.reset();  // stops observing, releases the bound instance
        if (s.service)
            s.service->Stop();
        s.service.reset();
        s.serviceRevision = s.machineRevision = ~0ull;
    });
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.stopping = true;
        worker = std::move(s.worker);
    }
    s.wake.notify_all();
    if (worker.joinable())
        worker.join();
    s.workerId = {};
#endif
}

void EmbedControllers::Bind(const std::shared_ptr<Emulator>& emulator)
{
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    RunSync([&s, emulator] {
        if (!s.session)
            return;
        s.session->Attach(emulator);
        if (s.session->Attached() != nullptr)
            s.session->Reapply();
    });
#else
    (void)emulator;
#endif
}

void EmbedControllers::Unbind(const Emulator* emulator)
{
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    RunSync([&s, emulator] {
        if (s.session && s.session->Attached() == emulator)
            s.session->Detach();
    });
#else
    (void)emulator;
#endif
}

void EmbedControllers::SetActive(bool active)
{
#ifdef ENABLE_CONTROLLERS
    _state->active = active;
#else
    (void)active;
#endif
}

std::vector<std::string> EmbedControllers::DeviceNames()
{
    std::vector<std::string> names;
#ifdef ENABLE_CONTROLLERS
    State& s = *_state;
    RunSync([&s, &names] {
        if (!s.service)
            return;
        for (const HostDeviceInfo& device : s.service->Router().Devices())
            if (IsPlayer(device))
                names.push_back(device.name);
    });
#endif
    return names;
}
