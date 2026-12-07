#include "platform/macos/gcbackend.h"

#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "devicedatabase.h"
#include "gcnames.h"
#include "platform/macos/gccompanion.h"

namespace controllers
{

namespace
{

class GameControllerBackend final : public IBackend
{
public:
    ~GameControllerBackend() override
    {
        Stop();
    }

    std::string Name() const override
    {
        return "gamecontroller";
    }

    bool Start(IBackendSink& sink, std::string& reason) override
    {
        std::lock_guard start(_startMutex);
        if (_companion)
            return true;
        _sink = &sink;
        // Set before Start: the pads already connected arrive on the companion's queue at once, and Added needs it
        _companion = std::make_unique<GcCompanion>();
        GcCompanion::Callbacks callbacks;
        callbacks.added = [this](const GcCompanion::Pad& pad) { Added(pad); };
        callbacks.removed = [this](const std::string& key) { Removed(key); };
        callbacks.control = [this](const std::string& key, const std::string& control, float value) {
            HostDeviceId id;
            {
                std::lock_guard lock(_mutex);
                const auto found = _pads.find(key);
                if (found == _pads.end())
                    return;
                id = found->second.id;
            }
            _sink->OnControl({id, control, value, 0});
        };
        if (_companion->Start(std::move(callbacks), reason))
            return true;
        _companion.reset();
        return false;
    }

    void Stop() override
    {
        std::lock_guard start(_startMutex);
        if (!_companion)
            return;
        _companion->Stop();  // no callback after this
        std::map<std::string, Known> gone;
        {
            std::lock_guard lock(_mutex);
            gone.swap(_pads);
        }
        for (const auto& [key, known] : gone)
            _sink->OnDeviceRemoved(known.id);
        _companion.reset();
    }

    size_t DeviceCount() const override
    {
        std::lock_guard lock(_mutex);
        return _pads.size();
    }

    bool HasRumble(const HostDeviceId& device) const override
    {
        return (RumbleActuators(device) & (kRumbleLow | kRumbleHigh)) != 0;
    }

    uint8_t RumbleActuators(const HostDeviceId& device) const override
    {
        std::lock_guard lock(_mutex);
        const Known* known = FindLocked(device);
        return known == nullptr ? 0 : known->pad.actuators;
    }

    std::string RumbleUnavailable(const HostDeviceId& device) const override
    {
        if (RumbleActuators(device) != 0)
            return {};
        return "GameController lists no haptics for this pad";
    }

    bool SetRumble(const HostDeviceId& device, const RumbleLevels& levels) override
    {
        const std::string key = KeyOf(device);
        return !key.empty() && _companion && _companion->SetRumble(key, levels);
    }

    BatteryState Battery(const HostDeviceId& device) const override
    {
        const std::string key = KeyOf(device);
        return key.empty() || !_companion ? BatteryState{} : _companion->Battery(key);
    }

    bool HasLight(const HostDeviceId& device) const override
    {
        std::lock_guard lock(_mutex);
        const Known* known = FindLocked(device);
        return known != nullptr && known->pad.light;
    }

    std::string LightUnavailable(const HostDeviceId& device) const override
    {
        return HasLight(device) ? std::string() : std::string("GameController lists no light for this pad");
    }

    bool SetLight(const HostDeviceId& device, const LightColor& color) override
    {
        const std::string key = KeyOf(device);
        return !key.empty() && HasLight(device) && _companion && _companion->SetLight(key, color);
    }

    std::vector<EndpointInfo> Endpoints(const HostDeviceId& device) const override
    {
        std::lock_guard lock(_mutex);
        const Known* known = FindLocked(device);
        if (known == nullptr)
            return {};
        EndpointInfo endpoint;
        endpoint.backend = Name();
        endpoint.name = known->pad.vendorName;
        endpoint.role = "input";
        endpoint.driver = "gamecontroller";
        endpoint.rumble = known->pad.actuators != 0;
        endpoint.light = known->pad.light;
        endpoint.battery = true;
        endpoint.detail = known->pad.productCategory.empty() ? std::string()
                                                             : "product category " + known->pad.productCategory;
        return {endpoint};
    }

    std::string RawReportsUnavailable(const HostDeviceId& device) const override
    {
        (void)device;
        return "GameController gives no raw reports";
    }

private:
    struct Known
    {
        HostDeviceId id;
        GcCompanion::Pad pad;
    };

    /// The database entry by the vendor name; GameController hides VID / PID, so a name the database does not know
    /// falls back to the product category ("DualSense", "Xbox One", "Switch Pro Controller")
    static DeviceMatch Match(const GcCompanion::Pad& pad)
    {
        DeviceIdentity identity;
        identity.name = pad.vendorName;
        identity.backend = "gamecontroller";
        DeviceMatch match = DeviceDatabase::Builtin().Lookup(identity);
        if (match.family == "generic" && !pad.productCategory.empty())
        {
            identity.name = pad.productCategory;
            DeviceMatch byCategory = DeviceDatabase::Builtin().Lookup(identity);
            if (byCategory.family != "generic")
                match = byCategory;
        }
        return match;
    }

    void Added(const GcCompanion::Pad& pad)
    {
        const DeviceMatch match = Match(pad);
        HostDeviceInfo info;
        {
            std::lock_guard lock(_mutex);
            if (_pads.count(pad.key) != 0)
                return;
            info.id = GcDeviceId(pad.vendorName, [this](const std::string& id) { return FindLocked(id) != nullptr; });
            info.name = pad.vendorName.empty() ? match.name : pad.vendorName;
            info.family = match.family;
            info.layout = match.layout;
            info.backend = Name();
            _pads[pad.key] = {info.id, pad};
        }
        _sink->OnDeviceAdded(info);
        if (_companion)
            _companion->SetInput(pad.key, true);  // its state first, then its changes
    }

    void Removed(const std::string& key)
    {
        HostDeviceId gone;
        {
            std::lock_guard lock(_mutex);
            const auto found = _pads.find(key);
            if (found == _pads.end())
                return;
            gone = found->second.id;
            _pads.erase(found);
        }
        _sink->OnDeviceRemoved(gone);
    }

    const Known* FindLocked(const HostDeviceId& device) const
    {
        for (const auto& [key, known] : _pads)
            if (known.id == device)
                return &known;
        return nullptr;
    }

    std::string KeyOf(const HostDeviceId& device) const
    {
        std::lock_guard lock(_mutex);
        for (const auto& [key, known] : _pads)
            if (known.id == device)
                return key;
        return {};
    }

    std::mutex _startMutex;  // Start / Stop
    mutable std::mutex _mutex;
    IBackendSink* _sink = nullptr;
    std::unique_ptr<GcCompanion> _companion;
    std::map<std::string, Known> _pads;  // by the companion's key
};

}  // namespace

std::unique_ptr<IBackend> CreateGameControllerBackend()
{
    return std::make_unique<GameControllerBackend>();
}

}  // namespace controllers
